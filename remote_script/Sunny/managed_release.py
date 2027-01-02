"""Explicit release of a Part whose Live objects are gone, without any write to Live.

The preview looks through the open Set for anything that could still be the Part's. The
approval looks again and must find the same. Neither proves anything about other saved
copies of the Set.
"""

from __future__ import annotations

import copy
import uuid
from collections import Counter
from collections.abc import Iterator
from typing import Any

from .handler import _finite_number, _lom_sequence
from .managed import _digest, _fingerprint, _key
from .managed_capacity import (
    guard_managed_response_capacity,
    make_room,
    require_response_capacity,
)
from .managed_recovery import ManagedRecovery, _text, _token
from .native_control import Refusal

RELEASE_SCHEMA_VERSION = 1
MAX_RELEASE_PREVIEWS = 16
MAX_LOOK_ALIKES = 64
MAX_LABEL = 256
NOTE_FIELDS = ("pitch", "start_time", "duration")


def _expected_note(value: Any) -> bool:
    return (
        type(value) is dict
        and set(value) == set(NOTE_FIELDS)
        and type(value["pitch"]) is int
        and 0 <= value["pitch"] <= 127
        and all(_finite_number(value[name]) for name in ("start_time", "duration"))
    )


def valid_preview_request(value: Any) -> bool:
    """What the Part was called and contained, and which of its operations are open."""
    return (
        type(value) is dict
        and set(value)
        == {
            "document_token",
            "project_key",
            "binding_key",
            "names",
            "notes",
            "operation_ids",
            "state_fingerprint",
        }
        and all(_key(value[name]) for name in ("document_token", "project_key", "binding_key"))
        and type(value["names"]) is list
        and len(value["names"]) <= 2
        and all(_text(name, 1024) for name in value["names"])
        and type(value["notes"]) is list
        and len(value["notes"]) <= 65536
        and all(map(_expected_note, value["notes"]))
        and type(value["operation_ids"]) is list
        and len(value["operation_ids"]) <= 4096
        and all(map(_key, value["operation_ids"]))
        and len(set(value["operation_ids"])) == len(value["operation_ids"])
        and _fingerprint(value["state_fingerprint"])
    )


def valid_release_request(value: Any) -> bool:
    """Approval of one exact preview."""
    return (
        type(value) is dict
        and set(value)
        == {
            "document_token",
            "operation_id",
            "project_key",
            "binding_key",
            "preview_token",
            "preview_fingerprint",
            "explicit_release",
        }
        and all(
            _key(value[name])
            for name in ("document_token", "operation_id", "project_key", "binding_key")
        )
        and _token(value["preview_token"])
        and _fingerprint(value["preview_fingerprint"])
        and value["explicit_release"] is True
    )


def _label(value: Any) -> str:
    if type(value) is not str:
        raise Refusal("ReleaseUnavailable: Live returned an invalid Track or Clip name")
    return value[:MAX_LABEL]


def _read(value: Any, what: str) -> tuple[Any, ...]:
    """Return a whole collection of Live; what cannot be read may hold the Part's objects."""
    items = _lom_sequence(value)
    if items is None:
        raise Refusal(f"ReleaseUnavailable: Live returned {what} that cannot be read")
    return items


class ManagedRelease:
    """Keep bounded single-use release previews for one document."""

    def __init__(self, registry: Any) -> None:
        """Attach to the registry whose bindings and operations are examined."""
        self._registry = registry
        self._previews: dict[str, dict[str, Any]] = {}
        # Operations that a release has given up. A late request must not run any more.
        self.closed: set[str] = set()

    def _retained(self, binding: tuple[str, str]) -> str:
        record = self._registry._bindings.get(binding)
        if record is None:
            return "none"
        complete = "content_fingerprint" in record
        if not self._registry._has_track(record):
            return "track_deleted" if complete else "partial_track_deleted"
        name = _label(record["track"].name)
        if complete:
            raise Refusal(
                f"ReleaseUnavailable: this Part's Track '{name}' is in the open Live Set; inspect "
                "the Part, then revise it or adopt it"
            )
        raise Refusal(f"ReleaseUnavailable: {self._registry._partial_remedy(record)}")

    def _operation(self, identity: str) -> dict[str, Any]:
        journal = self._registry._operations.get(identity)
        outcome = "unknown_operation" if journal is None else journal["outcome"]
        if outcome not in ("unknown_operation", "indeterminate"):
            raise Refusal(
                f"ReleaseUnavailable: operation {identity} can still be resolved; reconcile it "
                "first"
            )
        return {"operation_id": identity, "outcome": outcome}

    @staticmethod
    def _clips(track: Any) -> Iterator[tuple[str, int, Any]]:
        for index, slot in enumerate(track.clip_slots):
            if slot.has_clip:
                yield "session", index, slot.clip
        if track.is_foldable:
            return  # Live refuses a Group Track's Arrangement.
        for index, clip in enumerate(_read(track.arrangement_clips, "Arrangement Clips")):
            yield "arrangement", index, clip
        index = 0
        for lane in _read(track.take_lanes, "take lanes"):
            for clip in _read(lane.arrangement_clips, "take lane Clips"):
                yield "take_lane", index, clip
                index += 1

    @staticmethod
    def _notes(clip: Any) -> Counter[tuple[int, float, float]]:
        # Live keeps note times in finite precision; a thousandth of a beat is no musical change.
        return Counter(
            (note.pitch, round(float(note.start_time), 3), round(float(note.duration), 3))
            for note in _read(clip.get_all_notes_extended(), "notes")
        )

    def _examine(self, song: Any, request: dict[str, Any]) -> dict[str, Any]:
        """Describe the whole Set as far as it bears on this Part, or refuse with the remedy."""
        binding = (request["project_key"], request["binding_key"])
        operations = [self._operation(identity) for identity in request["operation_ids"]]
        retained = self._retained(binding)
        track_tag, clip_tag = self._registry._tags(*binding)
        names = [name.casefold() for name in request["names"]]
        other_owner = f"|{request['binding_key']}|"
        expected = Counter(
            (note["pitch"], round(float(note["start_time"]), 3), round(float(note["duration"]), 3))
            for note in request["notes"]
        )
        population = sum(expected.values())

        def named(label: str) -> list[str]:
            reasons = []
            if label.startswith("Sunny|") and other_owner in label:
                reasons.append("sunny_name_of_another_project")
            elif any(
                name == label.casefold() or (len(name) > 2 and name in label.casefold())
                for name in names
            ):
                reasons.append("part_name")
            return reasons

        rows: list[Any] = []
        found: list[dict[str, Any]] = []
        clip_count = 0
        for track_index, track in enumerate(song.tracks):
            track_name = track.name
            label = _label(track_name)
            if track_name == track_tag:
                raise Refusal(
                    f"ReleaseUnavailable: the open Live Set has the Track '{label}'. Preview and "
                    "adopt the Part; if the Track is incomplete or not wanted, delete it in Live "
                    "and preview the release again"
                )
            reasons = named(track_name)
            if reasons:
                found.append(
                    {
                        "track_index": track_index,
                        "track_name": label,
                        "location": "track",
                        "clip_index": None,
                        "clip_name": None,
                        "reasons": reasons,
                        "matching_notes": 0,
                        "note_count": 0,
                    }
                )
            clips = []
            for location, clip_index, clip in self._clips(track):
                clip_count += 1
                clip_name = clip.name
                if clip_name == clip_tag:
                    raise Refusal(
                        f"ReleaseUnavailable: the Track '{label}' has the Clip "
                        f"'{_label(clip_name)}'. To keep it, name that Track '{track_tag}', then "
                        "preview and adopt the Part; otherwise delete or rename the Clip in Live "
                        "and preview the release again"
                    )
                notes = self._notes(clip) if clip.is_midi_clip else Counter()
                count = sum(notes.values())
                matching = sum((notes & expected).values())
                reasons = named(clip_name)
                if population and 2 * matching >= population:
                    reasons.append("notes")
                if reasons:
                    found.append(
                        {
                            "track_index": track_index,
                            "track_name": label,
                            "location": location,
                            "clip_index": clip_index,
                            "clip_name": _label(clip_name),
                            "reasons": reasons,
                            "matching_notes": matching,
                            "note_count": count,
                        }
                    )
                clips.append([location, clip_index, clip_name, count, matching])
            rows.append([track_name, clips])
        return {
            "set_info": ManagedRecovery._set_info(song),
            "retained_binding": retained,
            "operations": operations,
            "tracks_examined": len(rows),
            "clips_examined": clip_count,
            "look_alikes": found[:MAX_LOOK_ALIKES],
            "look_alike_count": len(found),
            "set_fingerprint": _digest(rows),
        }

    def preview(self, song: Any, request: dict[str, Any]) -> dict[str, Any]:
        """Describe what a release would give up; change nothing."""
        registry = self._registry
        if request["document_token"] != registry._document_token:
            raise Refusal("ReleaseUnavailable: another Live Set is open now; preview again")
        token = uuid.uuid4().hex
        result = {
            "schema_version": RELEASE_SCHEMA_VERSION,
            "outcome": "previewed",
            "context": {
                "bridge_instance": registry._bridge_instance,
                "document_token": registry._document_token,
            },
            "project_key": request["project_key"],
            "binding_key": request["binding_key"],
            "preview_token": token,
            "request_fingerprint": _digest(request),
            **self._examine(song, request),
        }
        result["preview_fingerprint"] = _digest(result)
        require_response_capacity({"success": True, "value": result})
        make_room(self._previews, MAX_RELEASE_PREVIEWS)
        self._previews[token] = {
            "request": copy.deepcopy(request),
            "result": copy.deepcopy(result),
            "used": False,
        }
        return result

    def apply(
        self, song: Any, binding: tuple[str, str], request: dict[str, Any], operation: Any
    ) -> dict[str, Any]:
        """Give up exactly what was previewed, if a new look at the Set finds the same."""
        preview = self._previews.get(request["preview_token"])
        if preview is None or preview["used"]:
            raise Refusal("ReleaseUnavailable: this preview is unknown or used; preview again")
        preview["used"] = True
        result = preview["result"]
        if request["preview_fingerprint"] != result["preview_fingerprint"] or binding != (
            result["project_key"],
            result["binding_key"],
        ):
            raise Refusal("ReleaseUnavailable: the approval is for another preview")
        current = self._examine(song, preview["request"])
        if _digest(current) != _digest({name: result[name] for name in current}):
            raise Refusal("ReleaseUnavailable: the Live Set changed since; preview again")
        acknowledgement = {"approved_release": copy.deepcopy(result)}
        guard_managed_response_capacity(operation, acknowledgement)
        self.closed.update(row["operation_id"] for row in result["operations"])
        self._registry._bindings.pop(binding, None)
        return acknowledgement
