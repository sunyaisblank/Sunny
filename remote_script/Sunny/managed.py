"""Main-thread managed MIDI clip identities and retained operation outcomes.

This finite foundation does not adopt ownership from names/indices. MPE,
Follow Actions and envelope breakpoint populations are unobserved, so complete
destructive-update/recovery guards remain unavailable. There is no automatic
retry after partial mutation, and no compensating deletion except of the Track that a
create call has just made when Live gives its Clip a groove that cannot be removed.
"""

from __future__ import annotations

import copy
import hashlib
import json
import re
import struct
import threading
import uuid
from collections.abc import Generator
from typing import Any

from .handler import (
    _finite_number,
    _lom_sequence,
    _valid_note_dictionary,
    _valid_step_envelope_author,
    _valid_step_envelope_query,
)
from .managed_capacity import (
    guard_creation_response_capacity,
    guard_envelope_author_response_capacity,
    guard_managed_response_capacity,
    guard_note_response_capacity,
    guard_operation_reservation_capacity,
)
from .managed_envelope_revision import lane_mismatch
from .native_control import (
    GrooveUnavailable,
    Refusal,
    assign_property,
    check_native_peer,
    native_call,
)

MANAGED_SCHEMA_VERSION = 1
MANAGED_CALLS = frozenset(
    {
        "sunny_managed_routing_candidates",
        "sunny_managed_inspect_send",
        "sunny_managed_preview_routing",
        "sunny_managed_preview_group",
        "sunny_managed_apply_routing",
        "sunny_managed_preview_static_mixer",
        "sunny_managed_inspect_static_mixer",
        "sunny_managed_adopt_static_mixer",
        "sunny_managed_update_static_mixer",
        "sunny_managed_context",
        "sunny_managed_operation",
        "sunny_managed_observe",
        "sunny_managed_sample_envelope",
        "sunny_managed_create_clip",
        "sunny_managed_replace_clip",
        "sunny_managed_rebind",
        "sunny_managed_author_envelope",
        "sunny_managed_update_notes",
        "sunny_managed_revise_note_population",
        "sunny_managed_preview_adoption",
        "sunny_managed_adopt_clip",
        "sunny_managed_preview_release",
        "sunny_managed_release_binding",
        "sunny_managed_insert_device",
        "sunny_managed_update_device_parameters",
        "sunny_managed_preview_devices",
        "sunny_managed_inspect_devices",
        "sunny_managed_adopt_devices",
        "sunny_managed_update_clip_geometry",
        "sunny_managed_preview_song_settings",
        "sunny_managed_inspect_song_settings",
        "sunny_managed_apply_song_settings",
        "sunny_managed_preview_envelope_replacement",
        "sunny_managed_replace_envelope",
        "sunny_managed_update_device_modes",
    }
)
MANAGED_READS = frozenset(
    {
        "sunny_managed_routing_candidates",
        "sunny_managed_inspect_send",
        "sunny_managed_preview_routing",
        "sunny_managed_preview_group",
        "sunny_managed_preview_static_mixer",
        "sunny_managed_inspect_static_mixer",
        "sunny_managed_context",
        "sunny_managed_operation",
        "sunny_managed_observe",
        "sunny_managed_sample_envelope",
        "sunny_managed_preview_adoption",
        "sunny_managed_preview_release",
        "sunny_managed_preview_devices",
        "sunny_managed_inspect_devices",
        "sunny_managed_preview_song_settings",
        "sunny_managed_inspect_song_settings",
        "sunny_managed_preview_envelope_replacement",
    }
)
# Reads of a Part's retained objects. Adoption previews and Group previews find objects anew.
_PART_READS = MANAGED_READS - {
    "sunny_managed_context",
    "sunny_managed_operation",
    "sunny_managed_preview_adoption",
    "sunny_managed_preview_group",
    "sunny_managed_preview_release",
}
# Operations that do not start from a Part's retained objects, or that check them themselves.
_SELF_CHECKED = frozenset(
    {
        "sunny_managed_adopt_clip",
        "sunny_managed_apply_routing",
        "sunny_managed_create_clip",
        "sunny_managed_rebind",
        "sunny_managed_release_binding",
    }
)


def _key(value: Any) -> bool:
    return (
        type(value) is str
        and 0 < len(value) <= 64
        and all(
            character in "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-"
            for character in value
        )
    )


def _canonical_bytes(value: Any) -> bytes:
    """Schema1 typed encoding shared with C++; independent of JSON float spelling."""
    maximum_bytes = 16 * 1024 * 1024
    parts = [b"SM1;"]
    size = 4

    def append(chunk: bytes) -> None:
        nonlocal size
        size += len(chunk)
        if size > maximum_bytes:
            raise ValueError("Managed fingerprint payload exceeds 16 MiB")
        parts.append(chunk)

    def encode(item: Any, depth: int) -> None:
        if depth > 32:
            raise ValueError("Managed fingerprint nesting exceeds 32")
        if item is None:
            append(b"N;")
        elif type(item) is bool:
            append(b"T;" if item else b"F;")
        elif type(item) is int:
            if not -(1 << 63) <= item < (1 << 64):
                raise ValueError("Managed fingerprint integer is outside the wire domain")
            append(f"I{item};".encode("ascii"))
        elif type(item) is float:
            if not _finite_number(item):
                raise ValueError("Managed fingerprint float must be finite")
            append(b"D" + struct.pack(">d", item).hex().encode("ascii") + b";")
        elif type(item) is str:
            encoded = item.encode("utf-8")
            append(f"S{len(encoded)}:".encode("ascii"))
            append(encoded)
            append(b";")
        elif type(item) is list:
            append(f"A{len(item)}:[".encode("ascii"))
            for child in item:
                encode(child, depth + 1)
            append(b"]")
        elif type(item) is dict and all(type(name) is str for name in item):
            append(f"O{len(item)}:{{".encode("ascii"))
            for name in sorted(item):
                encode(name, depth + 1)
                encode(item[name], depth + 1)
            append(b"}")
        else:
            raise ValueError("Managed fingerprint value is outside the closed JSON domain")

    encode(value, 0)
    return b"".join(parts)


def _digest(value: Any) -> str:
    return hashlib.sha256(_canonical_bytes(value)).hexdigest()


def _fingerprint(value: Any) -> bool:
    return type(value) is str and len(value) == 64 and all(c in "0123456789abcdef" for c in value)


def _note_key(value: dict[str, Any]) -> tuple[Any, ...]:
    return (value["start_time"], value["pitch"], json.dumps(value, sort_keys=True))


_NOTE_FIELDS = frozenset(
    {
        "pitch",
        "start_time",
        "duration",
        "velocity",
        "mute",
        "probability",
        "velocity_deviation",
        "release_velocity",
    }
)
_UPDATE_FIELDS = _NOTE_FIELDS - {"probability", "velocity_deviation"}


def _valid_note_value(name: str, value: Any) -> bool:
    if name == "pitch":
        return type(value) is int and 0 <= value <= 127
    if name == "mute":
        return type(value) is bool
    if not _finite_number(value):
        return False
    if name == "duration":
        return float(value) > 0.0
    if name in ("velocity", "release_velocity"):
        return 0.0 <= float(value) <= 127.0
    if name == "probability":
        return 0.0 <= float(value) <= 1.0
    if name == "velocity_deviation":
        return -127.0 <= float(value) <= 127.0
    return name == "start_time"


def _valid_note_changes(changes: Any) -> bool:
    if type(changes) is not list or not 0 < len(changes) <= 65536:
        return False
    identities = set()
    for change in changes:
        if type(change) is not dict or set(change) != {"note_id", "expected", "updates"}:
            return False
        identity = change["note_id"]
        if type(identity) is not int or not -(1 << 31) <= identity < (1 << 31):
            return False
        if identity in identities:
            return False
        identities.add(identity)
        expected, updates = change["expected"], change["updates"]
        if (
            type(expected) is not dict
            or set(expected) != _NOTE_FIELDS
            or not all(_valid_note_value(name, value) for name, value in expected.items())
            or type(updates) is not dict
            or not updates
            or not set(updates) <= _UPDATE_FIELDS
            or not all(_valid_note_value(name, value) for name, value in updates.items())
            or ("start_time" in updates and float(updates["start_time"]) < 0.0)
        ):
            return False
    return True


def _semantic_note(note: dict[str, Any]) -> dict[str, Any]:
    return {
        name: (note[name] if name in ("pitch", "mute") else float(note[name]))
        for name in _NOTE_FIELDS
    }


def _proposed_notes(
    identity: dict[str, Any], changes: list[Any], clip_end: float
) -> dict[int, Any]:
    """Preflight the full proposed geometry before touching any native MidiNote."""
    if not identity["entire_clip_population_observed"]:
        raise Refusal("NotePopulationUnavailable: note revisions require Live 11.1+ full readback")
    before = {note["note_id"]: note for note in identity["notes"]}
    proposed = copy.deepcopy(before)
    geometry = set()
    for change in changes:
        note_id = change["note_id"]
        if note_id not in before or _digest(_semantic_note(before[note_id])) != _digest(
            _semantic_note(change["expected"])
        ):
            raise Refusal("Managed note identity/value drift: expected native note does not match")
        for name, value in change["updates"].items():
            proposed[note_id][name] = value if name in ("pitch", "mute") else float(value)
        note = proposed[note_id]
        if not all(_valid_note_value(name, note[name]) for name in _NOTE_FIELDS):
            raise Refusal("Managed proposed note is outside the finite native domain")
        if not 0.0 <= note["start_time"] < clip_end or not _finite_number(
            note["start_time"] + note["duration"]
        ):
            raise Refusal("Managed proposed note is outside the generated marker domain")
        if any(note[name] != before[note_id][name] for name in ("pitch", "start_time", "duration")):
            geometry.add(note_id)
    _geometry_admissible(before, proposed, geometry)
    return proposed


def _geometry_admissible(
    before: dict[int, Any], proposed: dict[int, Any], geometry: set[int]
) -> None:
    # No epsilon: adjacent half-open intervals are safe; any positive overlap
    # involving a moved/resized/repitched note can trigger Live's replacement.
    if not geometry:
        return
    if any(
        not _finite_number(note["start_time"] + note["duration"])
        for population in (before, proposed)
        for note in population.values()
    ):
        raise Refusal("NoteGeometryUnavailable: full-population interval endpoint is nonfinite")
    by_pitch: dict[int, list[Any]] = {}
    for note in proposed.values():
        by_pitch.setdefault(note["pitch"], []).append(note)
    for notes in by_pitch.values():
        if not any(note["note_id"] in geometry for note in notes):
            continue
        notes.sort(key=lambda note: note["start_time"])
        furthest_end = float("-inf")
        changed_end = float("-inf")
        for note in notes:
            start = note["start_time"]
            changed = note["note_id"] in geometry
            if (changed and furthest_end > start) or changed_end > start:
                raise Refusal("Managed note collision: same-pitch half-open intervals overlap")
            end = start + note["duration"]
            furthest_end = max(furthest_end, end)
            if changed:
                changed_end = max(changed_end, end)
    # The source-observed vector API does not establish atomic collision
    # handling for a batch. Until host-qualified, no destination may cover
    # another retained note's baseline interval, even if that note also moves.
    baseline: dict[int, list[Any]] = {}
    destinations: dict[int, list[Any]] = {}
    for note in before.values():
        baseline.setdefault(note["pitch"], []).append(note)
    for note_id in geometry:
        note = proposed[note_id]
        destinations.setdefault(note["pitch"], []).append(note)
    for pitch, targets in destinations.items():
        sources = sorted(baseline.get(pitch, []), key=lambda note: note["start_time"])
        targets.sort(key=lambda note: note["start_time"] + note["duration"])
        cursor = 0
        furthest: list[Any] = []
        for target in targets:
            end = target["start_time"] + target["duration"]
            while cursor < len(sources) and sources[cursor]["start_time"] < end:
                furthest.append(sources[cursor])
                furthest.sort(key=lambda note: note["start_time"] + note["duration"], reverse=True)
                del furthest[2:]
                cursor += 1
            if any(
                source["note_id"] != target["note_id"]
                and source["start_time"] + source["duration"] > target["start_time"]
                for source in furthest
            ):
                raise Refusal(
                    "IntermediateCollisionUnavailable: destination covers another retained baseline note"
                )


def _valid_population_request(value: dict[str, Any]) -> bool:
    changes: Any = value.get("changes")
    deletions: Any = value.get("deletions")
    additions: Any = value.get("additions")
    if any(
        type(items) is not list or len(items) > 65536 for items in (changes, deletions, additions)
    ):
        return False
    if not any((changes, deletions, additions)) or (changes and not _valid_note_changes(changes)):
        return False
    ids = {c["note_id"] for c in changes}
    for deletion in deletions:
        if (
            type(deletion) is not dict
            or set(deletion) != {"note_id", "expected"}
            or type(deletion["note_id"]) is not int
            or not -(1 << 31) <= deletion["note_id"] < (1 << 31)
            or deletion["note_id"] in ids
            or type(deletion["expected"]) is not dict
            or set(deletion["expected"]) != _NOTE_FIELDS
            or not all(_valid_note_value(k, v) for k, v in deletion["expected"].items())
        ):
            return False
        ids.add(deletion["note_id"])
    keys = set()
    for addition in additions:
        if (
            type(addition) is not dict
            or set(addition) != {"note_key", "note"}
            or type(addition["note_key"]) is not str
            or not re.fullmatch(r"e[1-9][0-9]{0,19}_n(?:0|[1-9][0-9]{0,4})", addition["note_key"])
            or addition["note_key"] in keys
            or type(addition["note"]) is not dict
            or set(addition["note"]) != _NOTE_FIELDS
            or not all(_valid_note_value(k, v) for k, v in addition["note"].items())
            or float(addition["note"]["start_time"]) < 0.0
        ):
            return False
        event, ordinal = addition["note_key"][1:].split("_n")
        if int(event) > (1 << 64) - 1 or int(ordinal) > 65535:
            return False
        keys.add(addition["note_key"])
    return True


def _proposed_population(
    identity: dict[str, Any], request: dict[str, Any], clip_end: float
) -> dict[int, Any]:
    if not identity["entire_clip_population_observed"]:
        raise Refusal(
            "NotePopulationUnavailable: population revisions require Live 11.1+ full readback"
        )
    before = {n["note_id"]: n for n in identity["notes"]}
    retained = dict(before)
    for deletion in request["deletions"]:
        note_id = deletion["note_id"]
        if note_id not in retained or _digest(_semantic_note(retained[note_id])) != _digest(
            _semantic_note(deletion["expected"])
        ):
            raise Refusal("Managed deletion identity/value drift")
        del retained[note_id]
    if len(retained) + len(request["additions"]) > 65536:
        raise Refusal("Managed final note population exceeds 65536")
    current = {"entire_clip_population_observed": True, "notes": list(retained.values())}
    proposed = (
        _proposed_notes(current, request["changes"], clip_end)
        if request["changes"]
        else copy.deepcopy(retained)
    )
    # Synthetic geometry IDs are private arithmetic labels, never native authority.
    final = copy.deepcopy(proposed)
    geometry = set()
    synthetic = -(1 << 31)
    for addition in request["additions"]:
        while synthetic in before or synthetic in final:
            synthetic += 1
        note = _semantic_note(addition["note"])
        if not 0.0 <= note["start_time"] < clip_end or not _finite_number(
            note["start_time"] + note["duration"]
        ):
            raise Refusal("Managed addition outside generated finite marker domain")
        final[synthetic] = {"note_id": synthetic, **note}
        geometry.add(synthetic)
        synthetic += 1
    _geometry_admissible(proposed, final, geometry)
    return proposed


def valid_managed_request(name: str, args: list[Any]) -> bool:
    """Admit one closed managed operation family; malformed input never reaches Live."""
    if name == "sunny_managed_context":
        return not args
    if name not in MANAGED_CALLS or len(args) != 1 or type(args[0]) is not dict:
        return False
    value = args[0]
    if name in (
        "sunny_managed_routing_candidates",
        "sunny_managed_inspect_send",
        "sunny_managed_preview_routing",
        "sunny_managed_preview_group",
        "sunny_managed_apply_routing",
    ):
        from .managed_routing import valid_request

        return valid_request(name, value)
    if name in ("sunny_managed_preview_envelope_replacement", "sunny_managed_replace_envelope"):
        from .managed_envelope_revision import valid_revision_request

        envelope_accepted: bool = valid_revision_request(name, args)
        return envelope_accepted
    if name == "sunny_managed_update_clip_geometry":
        from .managed_geometry import valid_managed_geometry_request

        geometry_accepted: bool = valid_managed_geometry_request(name, args)
        return geometry_accepted
    if name in (
        "sunny_managed_preview_static_mixer",
        "sunny_managed_inspect_static_mixer",
        "sunny_managed_adopt_static_mixer",
        "sunny_managed_update_static_mixer",
    ):
        from .managed_mixer import valid_request

        return len(args) == 1 and valid_request(name, value)
    if name in (
        "sunny_managed_preview_song_settings",
        "sunny_managed_inspect_song_settings",
        "sunny_managed_apply_song_settings",
    ):
        from .managed_song_settings import valid_request

        song_accepted: bool = valid_request(name, value)
        return song_accepted
    if name in (
        "sunny_managed_insert_device",
        "sunny_managed_update_device_parameters",
        "sunny_managed_update_device_modes",
        "sunny_managed_preview_devices",
        "sunny_managed_inspect_devices",
        "sunny_managed_adopt_devices",
    ):
        from .managed_devices import valid_managed_device_request

        device_accepted: bool = valid_managed_device_request(name, args)
        return device_accepted
    if name in ("sunny_managed_preview_release", "sunny_managed_release_binding"):
        from .managed_release import valid_preview_request as valid_release_preview
        from .managed_release import valid_release_request

        release_accepted: bool = (
            valid_release_preview(value)
            if name == "sunny_managed_preview_release"
            else valid_release_request(value)
        )
        return release_accepted
    if name in ("sunny_managed_preview_adoption", "sunny_managed_adopt_clip"):
        from .managed_recovery import valid_adoption_request, valid_preview_request

        recovery_accepted: bool = (
            valid_preview_request(value)
            if name == "sunny_managed_preview_adoption"
            else valid_adoption_request(value)
        )
        return recovery_accepted
    if not _key(value.get("document_token")):
        return False
    if name == "sunny_managed_operation":
        return set(value) == {"document_token", "operation_id"} and _key(value["operation_id"])
    binding_keys = {"document_token", "project_key", "binding_key"}
    if not _key(value.get("project_key")) or not _key(value.get("binding_key")):
        return False
    if name == "sunny_managed_observe":
        return set(value) == binding_keys
    if name == "sunny_managed_sample_envelope":
        return set(value) == binding_keys | {"parameter", "sample_times"} and (
            _valid_step_envelope_query(
                {"parameter": value["parameter"], "sample_times": value["sample_times"]}
            )
            and len(value["sample_times"]) <= 65536
            and value["parameter"]["kind"] in ("volume", "panning", "send")
        )
    operation_keys = binding_keys | {"operation_id"}
    if not _key(value.get("operation_id")):
        return False
    if name == "sunny_managed_rebind":
        return (
            set(value) == operation_keys | {"expected_manifest"}
            and type(value["expected_manifest"]) is dict
            and type(value["expected_manifest"].get("schema_version")) is int
            and value["expected_manifest"].get("schema_version") == MANAGED_SCHEMA_VERSION
        )
    if name == "sunny_managed_author_envelope":
        return (
            set(value) == operation_keys | {"expected_content_fingerprint", "lane"}
            and _fingerprint(value["expected_content_fingerprint"])
            and _valid_step_envelope_author(value["lane"])
            and value["lane"]["parameter"]["kind"] in ("volume", "panning", "send")
        )
    if name == "sunny_managed_revise_note_population":
        return (
            set(value)
            == operation_keys
            | {"expected_content_fingerprint", "changes", "deletions", "additions"}
            and _fingerprint(value["expected_content_fingerprint"])
            and _valid_population_request(value)
        )
    if name == "sunny_managed_update_notes":
        return (
            set(value) == operation_keys | {"expected_content_fingerprint", "changes"}
            and _fingerprint(value["expected_content_fingerprint"])
            and _valid_note_changes(value["changes"])
        )
    expected = operation_keys | {
        "clip_end",
        "signature_numerator",
        "signature_denominator",
        "notes",
    }
    if name == "sunny_managed_replace_clip":
        expected |= {"expected_content_fingerprint"}
        if not _fingerprint(value.get("expected_content_fingerprint")):
            return False
    return (
        set(value) == expected
        and _finite_number(value["clip_end"])
        and value["clip_end"] > 0.0
        and type(value["signature_numerator"]) is int
        and 1 <= value["signature_numerator"] <= 99
        and type(value["signature_denominator"]) is int
        and value["signature_denominator"] in (1, 2, 4, 8, 16)
        and type(value["notes"]) is list
        and (not value["notes"] or _valid_note_dictionary({"notes": value["notes"]}))
        and all(float(note["start_time"]) < float(value["clip_end"]) for note in value["notes"])
    )


TRACK_DELETED = (
    "this Part's Track was deleted from the Live Set. Undo the deletion in Live, then preview "
    "and adopt the Part again; or preview and approve the release of the Part, then create it again"
)
PARTIAL_TRACK_DELETED = (
    "writing this Part stopped halfway, and its Track was deleted since. "
    "Preview and approve the release of the Part, then create it again"
)


class ManagedRegistry:
    """Retain actual Live objects and operation records across TCP reconnects."""

    def __init__(self, surface: Any) -> None:
        self._main_thread = threading.get_ident()
        self._surface = surface
        self._handler: Any = None
        self._song: Any = None
        self._bridge_instance = uuid.uuid4().hex
        self._document_token = uuid.uuid4().hex
        self._bindings: dict[tuple[str, str], dict[str, Any]] = {}
        self._operations: dict[str, dict[str, Any]] = {}
        self._author_context: Any = None
        self._reset_helpers()

    def _reset_helpers(self) -> None:
        from .legacy import LegacyAuthority
        from .managed_devices import ManagedDevices
        from .managed_envelope_revision import ManagedEnvelopeRevision
        from .managed_geometry import ManagedGeometry
        from .managed_mixer import ManagedMixer
        from .managed_recovery import ManagedRecovery
        from .managed_release import ManagedRelease
        from .managed_routing import ManagedRouting
        from .managed_song_settings import ManagedSongSettings
        from .ordinary_clip import OrdinaryClips

        self._devices = ManagedDevices(self)
        self._routing = ManagedRouting(self)
        self._mixer = ManagedMixer(self)
        self._recovery = ManagedRecovery(self, self._devices)
        self._release = ManagedRelease(self)
        self._geometry = ManagedGeometry(self)
        self._song_settings = ManagedSongSettings(self)
        self._envelope_revision = ManagedEnvelopeRevision(self)
        self._ordinary = OrdinaryClips(self)
        self._legacy = LegacyAuthority(self)

    def attach_handler(self, handler: Any) -> None:
        """Supply the existing adapter; all callbacks still run on its Live dispatch."""
        self._handler = handler

    @staticmethod
    def _same(first: Any, second: Any) -> bool:
        return first is second or first == second

    def _has_track(self, record: dict[str, Any]) -> bool:
        return any(self._same(track, record["track"]) for track in self._ensure_document().tracks)

    def _require_track(self, request: dict[str, Any]) -> None:
        """Refuse work on a retained Part whose Track is gone, before touching its dead handles."""
        record = self._bindings.get((request.get("project_key"), request.get("binding_key")))
        if record is not None and not self._has_track(record):
            complete = "content_fingerprint" in record
            raise Refusal(
                f"RecoveryUnavailable: {TRACK_DELETED if complete else PARTIAL_TRACK_DELETED}"
            )

    @staticmethod
    def _partial_remedy(record: dict[str, Any]) -> str:
        """How to go on after a creation that stopped halfway."""
        return (
            "writing this Part stopped halfway. Delete the Track "
            f"'{str(record['track'].name)[:200]}' in Live, then preview and approve the "
            "release of the Part and create it again"
        )

    def _is_complete(self, record: dict[str, Any]) -> bool:
        """Whether the Part was created or adopted in full and its Track is still in the Set."""
        return "content_fingerprint" in record and self._has_track(record)

    def _ensure_document(self) -> Any:
        if threading.get_ident() != self._main_thread:
            raise Refusal("Native document authority requires the Live main thread")
        song = self._surface.song()
        if self._song is None:
            self._song = song
        elif not self._same(self._song, song):
            self._ordinary.close()
            self._legacy.close()
            self._song = song
            self._document_token = uuid.uuid4().hex
            self._bindings.clear()
            self._operations.clear()
            self._author_context = None
            self._reset_helpers()
        return song

    @property
    def workflow_open(self) -> bool:
        """Whether a connected client is between two steps of a legacy workflow."""
        peers = [scope.get("peer") for scope in self._legacy.scopes.values()]
        return any(peer is not None and not peer.revoked.is_set() for peer in peers)

    def dispatch_ordinary(
        self, name: str, args: list[Any]
    ) -> dict[str, Any] | Generator[None, None, dict[str, Any]]:
        """Select the helper only after refreshing the shared document epoch."""
        self._ensure_document()
        return self._ordinary.dispatch(name, args[0])

    def dispatch_legacy(
        self, name: str, args: list[Any]
    ) -> dict[str, Any] | Generator[None, None, dict[str, Any]]:
        """Use the common main-thread epoch and shared operation-ID domain."""
        self._ensure_document()
        return self._legacy.dispatch(name, args[0])

    @staticmethod
    def _tags(project: str, binding: str) -> tuple[str, str]:
        return f"Sunny|{project}|{binding}|track", f"Sunny|{project}|{binding}|clip"

    def _indices(self, record: dict[str, Any]) -> tuple[int, int]:
        import Live

        song = self._ensure_document()
        if (
            not isinstance(record["track"], Live.Track.Track)
            or not isinstance(record["slot"], Live.ClipSlot.ClipSlot)
            or not isinstance(record["clip"], Live.Clip.Clip)
            or not self._same(record["clip"].canonical_parent, record["slot"])
            or not self._same(record["slot"].canonical_parent, record["track"])
        ):
            raise Refusal("Managed native Track/Clip/ClipSlot parent identity changed")
        tracks = [i for i, track in enumerate(song.tracks) if self._same(track, record["track"])]
        if len(tracks) != 1:
            raise Refusal("Managed Track identity is no longer uniquely in this Live Set")
        slots = [
            i
            for i, slot in enumerate(record["track"].clip_slots)
            if self._same(slot, record["slot"])
        ]
        if len(slots) != 1 or not self._same(record["slot"].clip, record["clip"]):
            raise Refusal("Managed Clip/ClipSlot identity changed")
        return tracks[0], slots[0]

    def _capture(self, record: dict[str, Any]) -> dict[str, Any]:
        """Observe the finite note-only content boundary without GUI-unit assumptions."""
        handler = self._handler
        track_index, slot_index = self._indices(record)
        track, clip = record["track"], record["clip"]
        reasons = []
        if handler._device_chain(track):
            reasons.append("Native devices/racks are outside this initial complete manifest")
        slot_states = [
            slot.has_clip for slot in track.clip_slots if not self._same(slot, record["slot"])
        ]
        if any(type(state) is not bool for state in slot_states):
            raise Refusal("Managed ClipSlot returned invalid occupied state")
        other_clips = any(slot_states)
        if other_clips:
            reasons.append("Other Session content on the managed Track is outside this binding")
        clip_properties = {}
        for name in (
            "name",
            "signature_numerator",
            "signature_denominator",
            "start_marker",
            "end_marker",
            "loop_start",
            "loop_end",
            "looping",
            "muted",
            "has_envelopes",
            "has_groove",
            "is_session_clip",
            "is_arrangement_clip",
            "is_midi_clip",
            "is_audio_clip",
            "is_playing",
            "is_recording",
            "is_overdubbing",
            "is_triggered",
            "will_record_on_start",
            "launch_mode",
            "launch_quantization",
            "legato",
            "velocity_amount",
        ):
            clip_properties[name] = handler._serialise(getattr(clip, name))
        if type(clip_properties["name"]) is not str:
            raise Refusal("Managed Clip returned an invalid name")
        for name in ("start_marker", "end_marker", "loop_start", "loop_end", "velocity_amount"):
            if not _finite_number(clip_properties[name]):
                raise Refusal(f"Managed Clip returned invalid {name}")
        for name in (
            "signature_numerator",
            "signature_denominator",
            "launch_mode",
            "launch_quantization",
        ):
            if type(clip_properties[name]) is not int:
                raise Refusal(f"Managed Clip returned invalid {name}")
        for name in set(clip_properties) - {
            "name",
            "start_marker",
            "end_marker",
            "loop_start",
            "loop_end",
            "velocity_amount",
            "signature_numerator",
            "signature_denominator",
            "launch_mode",
            "launch_quantization",
        }:
            if type(clip_properties[name]) is not bool:
                raise Refusal(f"Managed Clip returned invalid Boolean {name}")
        if not (
            clip_properties["is_session_clip"] is True
            and clip_properties["is_arrangement_clip"] is False
            and clip_properties["is_midi_clip"] is True
            and clip_properties["is_audio_clip"] is False
            and clip_properties["looping"] is False
            and clip_properties["start_marker"] == 0.0
            and clip_properties["end_marker"] > 0.0
        ):
            reasons.append(
                "Only the generated nonlooping MIDI Session marker interval is supported"
            )
        if clip_properties["has_envelopes"] is not False:
            reasons.append("Complete native envelope breakpoint population is unavailable")
        if clip_properties["has_groove"] is not False:
            reasons.append("Groove content is outside this finite manifest")
        entire_notes = callable(getattr(clip, "get_all_notes_extended", None))
        if entire_notes:
            notes = clip.get_all_notes_extended()
        else:
            notes = clip.get_notes_extended(
                from_pitch=0,
                pitch_span=128,
                from_time=0.0,
                time_span=max(float(clip.end_marker), float(clip.loop_end)),
            )
            reasons.append(
                "Entire Clip note population is unavailable outside the finite legacy range"
            )
        values = handler._midi_notes_dictionary(notes)["notes"]
        ids = [note["note_id"] for note in values]
        if (
            len(set(ids)) != len(ids)
            or any(
                type(identity) is not int or not -(1 << 31) <= identity < (1 << 31)
                for identity in ids
            )
            or any(
                not all(_valid_note_value(name, note[name]) for name in _NOTE_FIELDS)
                for note in values
            )
        ):
            raise Refusal(
                "Managed Clip returned invalid or duplicate native note identities/values"
            )
        # IDs locate current events, while semantic values survive a possible
        # host reopen ID change. Every observed event/property remains included.
        semantic_notes = [
            {name: value for name, value in note.items() if name != "note_id"} for note in values
        ]
        semantic_notes.sort(key=_note_key)
        identity = {
            "entire_clip_population_observed": entire_notes,
            "notes": sorted(values, key=lambda note: note["note_id"]),
        }
        track_properties = {}
        for name in (
            "name",
            "mute",
            "solo",
            "arm",
            "implicit_arm",
            "is_frozen",
            "is_grouped",
            "back_to_arranger",
            "has_audio_input",
            "has_midi_input",
            "has_audio_output",
            "has_midi_output",
        ):
            track_properties[name] = handler._serialise(getattr(track, name))
        if type(track_properties["name"]) is not str:
            raise Refusal("Managed Track returned an invalid name")
        if any(
            type(value) is not bool for name, value in track_properties.items() if name != "name"
        ):
            raise Refusal("Managed Track returned invalid Boolean state")
        if (
            track_properties["is_grouped"] is not False
            or track_properties["is_frozen"] is not False
        ):
            reasons.append("Grouped/frozen Track state is unsupported")
        content_counts: dict[str, int | None] = {}
        for name in ("arrangement_clips", "take_lanes"):
            try:
                sequence = _lom_sequence(getattr(track, name))
                if sequence is None:
                    raise Refusal(f"Invalid {name} collection")
                content_counts[name] = len(sequence)
                if sequence:
                    reasons.append(f"Nonempty {name} is outside this managed Session binding")
            except AttributeError:
                content_counts[name] = None
                reasons.append(f"{name} content was not observed")
        mixer = track.mixer_device
        if not self._same(mixer.canonical_parent, track):
            raise Refusal("Managed mixer does not belong to the native Track")
        mixer_state = {
            "panning_mode": handler._serialise(mixer.panning_mode),
            "crossfade_assign": handler._serialise(mixer.crossfade_assign),
        }
        for name, allowed in (("panning_mode", (0, 1)), ("crossfade_assign", (0, 1, 2))):
            if type(mixer_state[name]) is not int or mixer_state[name] not in allowed:
                raise Refusal(f"Managed mixer returned invalid {name}")
        for name in ("volume", "panning", "track_activator"):
            parameter = getattr(mixer, name)
            if not self._same(parameter.canonical_parent, mixer):
                raise Refusal("Managed parameter does not belong to the native mixer")
            mixer_state[name] = self._parameter_manifest(parameter)
        mixer_state["sends"] = []
        for parameter in mixer.sends:
            if not self._same(parameter.canonical_parent, mixer):
                raise Refusal("Managed send does not belong to the native mixer")
            mixer_state["sends"].append(self._parameter_manifest(parameter))
        routing = {}
        for prefix in ("input", "output"):
            for suffix in ("type", "channel"):
                name = f"{prefix}_routing_{suffix}"
                routing[name] = handler._routing_dictionary(getattr(track, name), name)
        manifest = {
            "schema_version": MANAGED_SCHEMA_VERSION,
            "track": track_properties,
            "clip": clip_properties,
            "notes": semantic_notes,
            "mixer": mixer_state,
            "routing": routing,
            "content_counts": content_counts,
            "devices_empty": not bool(handler._device_chain(track)),
            "other_session_clips_empty": not other_clips,
            "entire_clip_population_observed": entire_notes,
            "mpe_note_expression_state_observed": False,
            "follow_actions_state_observed": False,
        }
        result = {
            "track_index": track_index,
            "slot_index": slot_index,
            "manifest": manifest,
            "content_fingerprint": _digest(manifest),
            "note_identity": identity,
            "note_identity_fingerprint": _digest(identity),
            "track_tag": record["track_tag"],
            "clip_tag": record["clip_tag"],
            "structural_boundary_complete": not reasons,
            "content_boundary_complete": False,
            "unavailable_reasons": reasons
            + [
                "MpeExpressionUnavailable: per-note expression fields were not observed",
                "FollowActionsUnavailable: Follow Action settings were not observed",
            ],
        }
        result.update(self._devices.capture(record))
        result.update(self._group_authority(record))
        return result

    def _group_authority(self, record: dict[str, Any]) -> dict[str, Any]:
        """Emit only the exact private current Group grant for these handles."""
        if record["track"].is_grouped is not True:
            return {}
        binding = record.get("_logical_binding")
        if binding is None:
            matching = [
                key
                for key, retained in self._bindings.items()
                if all(
                    self._same(retained.get(name), record.get(name))
                    for name in ("track", "slot", "clip")
                )
                and self._tags(*key) == (record["track_tag"], record["clip_tag"])
            ]
            if len(matching) != 1:
                return {}
            binding = matching[0]
        if self._tags(*binding) != (record["track_tag"], record["clip_tag"]):
            return {}
        return self._routing.capture_group_authority(*binding, record["track"])

    def _require_current_group(self, record: dict[str, Any]) -> None:
        """Grouped writes require a separate exact current hierarchy approval."""
        grouped = record["track"].is_grouped
        if type(grouped) is not bool:
            raise Refusal("Managed Track returned invalid grouped state")
        if grouped and not self._group_authority(record):
            raise Refusal("Managed Track requires an exact current Group grant")

    def _parameter_manifest(self, parameter: Any) -> dict[str, Any]:
        import Live

        if not isinstance(parameter, Live.DeviceParameter.DeviceParameter):
            raise Refusal("Managed mixer member is not a native DeviceParameter")
        result = {}
        for name in (
            "name",
            "original_name",
            "value",
            "min",
            "max",
            "is_quantized",
            "is_enabled",
            "state",
            "automation_state",
        ):
            result[name] = self._handler._serialise(getattr(parameter, name))
        if type(result["name"]) is not str or type(result["original_name"]) is not str:
            raise Refusal("Managed mixer parameter returned an invalid name")
        for name in ("value", "min", "max"):
            if not _finite_number(result[name]):
                raise Refusal("Managed mixer parameter has nonfinite internal domain")
        if not result["min"] <= result["value"] <= result["max"]:
            raise Refusal("Managed mixer value is outside its domain")
        if type(result["is_quantized"]) is not bool or type(result["is_enabled"]) is not bool:
            raise Refusal("Managed mixer parameter has invalid Boolean state")
        if any(
            type(result[name]) is not int or result[name] not in (0, 1, 2)
            for name in ("state", "automation_state")
        ):
            raise Refusal("Managed mixer parameter has invalid state")
        return result

    def _require_guard(
        self, record: dict[str, Any], fingerprint: str, *, destructive: bool = True
    ) -> dict[str, Any]:
        self._require_current_group(record)
        self._devices.verify_retained_chain(record)
        self._mixer.verify_retained_mixer(record)
        observation = self._capture(record)
        boundary = "content_boundary_complete" if destructive else "structural_boundary_complete"
        if not observation[boundary]:
            raise Refusal("RecoveryUnavailable: " + "; ".join(observation["unavailable_reasons"]))
        if (
            fingerprint != record.get("content_fingerprint")
            or fingerprint != observation["content_fingerprint"]
        ):
            raise Refusal(
                "Managed content drift: preserve user edits and require a new reviewed plan"
            )
        self._handler._step_clip_interval(record["clip"], idle=True)
        if record["track"].arm is not False or record["track"].implicit_arm is not False:
            raise Refusal("Managed Track must be unarmed")
        return observation

    def authorize_envelope(self, track: Any, clip: Any, parameter: Any) -> bool:
        """Authorize only the exact active managed lane using retained native objects."""
        self._ensure_document()
        context = self._author_context
        if context is None:
            return False
        record = context["record"]
        try:
            track_index, slot_index = self._indices(record)
            self._handler._step_clip_interval(clip, idle=True)
            path = f"song/tracks/{track_index}/clip_slots/{slot_index}/clip"
            _, selected, domain = self._handler._step_envelope_target(
                path, clip, context["selector"]
            )
            observed = self._capture(record)
            self._require_current_group(record)
            self._devices.verify_retained_chain(record)
            actual_manifest = copy.deepcopy(observed["manifest"])
            # Creating only this absent lane may change the presence bit.
            # Existing breakpoint populations remain unobserved and untouched.
            actual_manifest["clip"]["has_envelopes"] = context["before"]["manifest"]["clip"][
                "has_envelopes"
            ]
            if (
                not self._same(track, record["track"])
                or not self._same(clip, record["clip"])
                or not self._same(parameter, context["parameter"])
                or not self._same(parameter, selected)
                or domain["automation_state"] == 2
                or record["track"].arm is not False
                or record["track"].implicit_arm is not False
                or record["track"].is_frozen is not False
                or _digest(actual_manifest) != context["before"]["content_fingerprint"]
                or observed["note_identity_fingerprint"]
                != context["before"]["note_identity_fingerprint"]
            ):
                return False
            envelope = clip.automation_envelope(parameter)
            if not context["creation_authorized"]:
                if (
                    envelope is not None
                    or observed["content_fingerprint"] != context["before"]["content_fingerprint"]
                ):
                    return False
                context["creation_authorized"] = True
                check_native_peer()
                context["operation"]["native_mutation_started"] = True
            elif (
                not self._handler._envelope_valid(envelope)
                or observed["manifest"]["clip"]["has_envelopes"] is not True
            ):
                return False
            elif context["envelope"] is None:
                context["envelope"] = envelope
            elif not self._same(envelope, context["envelope"]):
                return False
        except Exception:
            return False
        return True

    def _require_in_place_guard(self, record: dict[str, Any], fingerprint: str) -> dict[str, Any]:
        self._require_current_group(record)
        self._devices.verify_retained_chain(record)
        self._mixer.verify_retained_mixer(record)
        observation = self._capture(record)
        if (
            fingerprint != record.get("content_fingerprint")
            or fingerprint != observation["content_fingerprint"]
            or observation["note_identity_fingerprint"] != record.get("note_identity_fingerprint")
        ):
            raise Refusal("Managed content/note identity drift: preserve user edits")
        if observation["note_identity"]["entire_clip_population_observed"] is not True:
            raise Refusal("RecoveryUnavailable: entire Clip note population is unavailable")
        self._handler._step_clip_interval(record["clip"], idle=True)
        if any(
            getattr(record["track"], name) is not False
            for name in ("arm", "implicit_arm", "is_frozen")
        ):
            raise Refusal("Managed Track must be unarmed and unfrozen")
        return observation

    def dispatch(self, name: str, args: list[Any]) -> dict[str, Any]:
        """Run one managed operation on Live's main thread, retaining its outcome."""
        song = self._ensure_document()
        if name == "sunny_managed_context":
            return {
                "schema_version": MANAGED_SCHEMA_VERSION,
                "bridge_instance": self._bridge_instance,
                "document_token": self._document_token,
            }
        request = args[0]
        if name in _PART_READS:
            self._require_track(request)
        if name == "sunny_managed_routing_candidates":
            return self._routing.candidates(request)
        if name == "sunny_managed_inspect_send":
            return self._routing.inspect_send(request)
        if name == "sunny_managed_preview_routing":
            return self._routing.preview(request)
        if name == "sunny_managed_preview_group":
            return self._routing.preview_group(request)
        if name == "sunny_managed_observe":
            return self._observe(song, request)
        if name == "sunny_managed_sample_envelope":
            return self._sample_envelope(song, request)
        if name == "sunny_managed_preview_adoption":
            preview: dict[str, Any] = self._recovery.preview(request)
            return preview
        if name == "sunny_managed_preview_release":
            release_preview: dict[str, Any] = self._release.preview(song, request)
            return release_preview
        if name in ("sunny_managed_preview_devices", "sunny_managed_inspect_devices"):
            record = self._bindings.get((request["project_key"], request["binding_key"]))
            if record is None:
                raise Refusal("RecoveryUnavailable: managed native handles were not retained")
            device_preview: dict[str, Any] = (
                self._devices.inspect(record, request)
                if name == "sunny_managed_inspect_devices"
                else self._devices.preview(record, request)
            )
            return device_preview
        if name == "sunny_managed_inspect_static_mixer":
            return self._mixer.inspect(request)
        if name == "sunny_managed_preview_static_mixer":
            return self._mixer.preview(request)
        if name == "sunny_managed_inspect_song_settings":
            return self._song_settings.inspect(request)
        if name == "sunny_managed_preview_song_settings":
            song_preview: dict[str, Any] = self._song_settings.preview(request)
            return song_preview
        if name == "sunny_managed_preview_envelope_replacement":
            record = self._bindings.get((request["project_key"], request["binding_key"]))
            if record is None:
                raise Refusal("RecoveryUnavailable: managed native handles were not retained")
            envelope_preview: dict[str, Any] = self._envelope_revision.preview(record, request)
            return envelope_preview
        if request["document_token"] != self._document_token:
            return {"outcome": "unknown_epoch", "document_token": self._document_token}
        if name == "sunny_managed_operation":
            existing = self._operations.get(request["operation_id"])
            if existing is not None and existing.get("ordinary") is True:
                raise Refusal("Operation token belongs to the ordinary Clip journal family")
            return copy.deepcopy(
                self._operations.get(
                    request["operation_id"],
                    {
                        "outcome": "unknown_operation",
                        "document_token": self._document_token,
                        "operation_id": request["operation_id"],
                    },
                )
            )
        binding = (request["project_key"], request["binding_key"])
        operation_id = request["operation_id"]
        fingerprint = _digest({"name": name, "request": request})
        previous = self._operations.get(operation_id)
        if previous is not None:
            if previous.get("ordinary") is True:
                raise Refusal("Operation token belongs to another immutable journal family")
            if previous["request_fingerprint"] != fingerprint:
                raise Refusal("Managed operation token was reused with different content")
            return copy.deepcopy(previous)
        if operation_id in self._release.closed:
            raise Refusal("This operation was given up when its Part was released; it cannot run")
        if len(self._operations) >= 4096:
            raise Refusal(
                "Managed journal is full; records are never evicted to permit duplicate execution"
            )
        # Reserve before ANY native mutation. Retain failures and partial objects;
        # replaying a failed record reports it and never starts another mutation.
        operation = {
            "document_token": self._document_token,
            "operation_id": operation_id,
            "request_fingerprint": fingerprint,
            "request": copy.deepcopy(request),
            "name": name,
            "outcome": "pending",
            "native_mutation_started": False,
        }
        guard_operation_reservation_capacity(operation)
        self._operations[operation_id] = operation
        try:
            self._handler.require_managed_live()
            if name not in _SELF_CHECKED:
                self._require_track(request)
                retained = self._bindings.get(binding)
                if retained is not None and retained["clip"] is None:
                    raise Refusal(f"RecoveryUnavailable: {self._partial_remedy(retained)}")
            if name == "sunny_managed_adopt_clip":
                result = self._recovery.adopt(binding, request, operation)
            elif name == "sunny_managed_release_binding":
                result = self._release.apply(song, binding, request, operation)
            elif name == "sunny_managed_apply_routing":
                result = self._routing.apply(binding, request, operation)
            elif name in ("sunny_managed_adopt_static_mixer", "sunny_managed_update_static_mixer"):
                record = self._bindings.get(binding)
                if record is None:
                    raise Refusal("StaticMixerUnavailable: retained Part binding required")
                result = (
                    self._mixer.adopt(record, request, operation)
                    if name == "sunny_managed_adopt_static_mixer"
                    else self._mixer.apply(record, request, operation)
                )
            elif name == "sunny_managed_apply_song_settings":
                result = self._song_settings.apply(binding, request, operation)
            elif name == "sunny_managed_update_clip_geometry":
                record = self._bindings.get(binding)
                if record is None:
                    raise Refusal("RecoveryUnavailable: managed native handles were not retained")
                result = self._geometry.apply(record, request, operation)
            elif name == "sunny_managed_replace_envelope":
                record = self._bindings.get(binding)
                if record is None:
                    raise Refusal("RecoveryUnavailable: managed native handles were not retained")
                result = self._envelope_revision.apply(record, request, operation)
            elif name in (
                "sunny_managed_insert_device",
                "sunny_managed_update_device_parameters",
                "sunny_managed_update_device_modes",
                "sunny_managed_adopt_devices",
            ):
                record = self._bindings.get(binding)
                if record is None:
                    raise Refusal("RecoveryUnavailable: managed native handles were not retained")
                result = (
                    self._devices.adopt(record, request, operation)
                    if name == "sunny_managed_adopt_devices"
                    else self._devices.apply(name, record, request, operation)
                )
            elif name == "sunny_managed_create_clip":
                result = self._create(song, binding, request, operation)
            elif name == "sunny_managed_replace_clip":
                record = self._bindings.get(binding)
                if record is None:
                    raise Refusal("RecoveryUnavailable: managed native handles were not retained")
                self._require_guard(record, request["expected_content_fingerprint"])
                guard_creation_response_capacity(operation)
                check_native_peer()
                operation["native_mutation_started"] = True
                native_call(record["slot"].delete_clip)
                record["clip"] = None
                self._fill_clip(record, request, operation)
                result = self._seal(record)
            elif name == "sunny_managed_rebind":
                result = self._rebind(song, binding, request)
            elif name == "sunny_managed_revise_note_population":
                result = self._revise_population(binding, request, operation)
            elif name == "sunny_managed_update_notes":
                result = self._update_notes(binding, request, operation)
            else:
                record = self._bindings.get(binding)
                if record is None:
                    raise Refusal("RecoveryUnavailable: managed native handles were not retained")
                before = self._require_in_place_guard(
                    record, request["expected_content_fingerprint"]
                )
                track_index, slot_index = self._indices(record)
                path = f"song/tracks/{track_index}/clip_slots/{slot_index}/clip"
                _, parameter, domain = self._handler._step_envelope_target(
                    path, record["clip"], request["lane"]["parameter"]
                )
                lane = request["lane"]
                mismatch = lane_mismatch(
                    self._handler._step_clip_playback_end(record["clip"]), domain, lane
                )
                if mismatch:
                    raise Refusal(f"EnvelopeAuthoringUnavailable: {mismatch}")
                if any(
                    not callable(getattr(record["clip"], method, None))
                    for method in ("automation_envelope", "create_automation_envelope")
                ):
                    raise Refusal("Native Python envelope authoring API is unavailable")
                if record["clip"].automation_envelope(parameter) is not None:
                    raise Refusal(
                        "EnvelopeRevisionUnavailable: an existing target lane is preserved"
                    )
                guard_envelope_author_response_capacity(operation, before, domain)
                self._author_context = {
                    "record": record,
                    "parameter": parameter,
                    "selector": lane["parameter"],
                    "before": before,
                    "operation": operation,
                    "creation_authorized": False,
                    "envelope": None,
                }
                acknowledgement = self._handler._author_step_envelope(
                    path, record["clip"], request["lane"]
                )
                if not self.authorize_envelope(record["track"], record["clip"], parameter):
                    raise Refusal("Managed lane final identity/content guard changed")
                result = {"acknowledgement": acknowledgement, **self._seal(record)}
            guard_managed_response_capacity(operation, result)
            operation.update({"outcome": "acknowledged", "result": result})
        except Exception as error:
            message = str(error)
            partial = self._bindings.get(binding)
            if (
                operation["native_mutation_started"]
                and partial is not None
                and "content_fingerprint" not in partial
                and self._has_track(partial)
            ):
                message = f"{message[:700]}. {self._partial_remedy(partial)}"
            operation.update(
                {
                    "outcome": "indeterminate"
                    if operation["native_mutation_started"]
                    else "declined",
                    "error": message[:1024],
                    "partial_binding_retained": binding in self._bindings,
                }
            )
        finally:
            self._author_context = None
        return copy.deepcopy(operation)

    def _sample_envelope(self, song: Any, request: dict[str, Any]) -> dict[str, Any]:
        observed = self._observe(song, request)
        if observed["outcome"] != "observed":
            return observed
        record = self._bindings[(request["project_key"], request["binding_key"])]
        track_index, slot_index = self._indices(record)
        path = f"song/tracks/{track_index}/clip_slots/{slot_index}/clip"
        sampled = self._handler._get_step_envelope(
            path,
            record["clip"],
            {"parameter": request["parameter"], "sample_times": request["sample_times"]},
        )
        # Resolve and capture again within the same main-thread read dispatch.
        # No receipt/guard is refreshed, and samples are not breakpoint coverage.
        result = self._observe(song, request)
        if result["outcome"] == "observed":
            result["envelope"] = sampled
        return result

    def _observe(self, song: Any, request: dict[str, Any]) -> dict[str, Any]:
        result = {
            "schema_version": MANAGED_SCHEMA_VERSION,
            "context": {
                "bridge_instance": self._bridge_instance,
                "document_token": self._document_token,
            },
            "project_key": request["project_key"],
            "binding_key": request["binding_key"],
            "outcome": "unknown_epoch",
            "ownership_retained": False,
        }
        if request["document_token"] != self._document_token:
            return result
        record = self._bindings.get((request["project_key"], request["binding_key"]))
        if record is None:
            result["outcome"] = "recovery_unavailable"
        elif record.get("clip") is None or record.get("slot") is None:
            matches = [
                index
                for index, track in enumerate(song.tracks)
                if self._same(track, record["track"])
            ]
            result.update(
                {
                    "outcome": "partial_binding",
                    "native_handles_retained": True,
                    "known_track_index": matches[0] if len(matches) == 1 else None,
                    "recovery_available": False,
                }
            )
        else:
            # Inspection observes drift; it never refreshes mutation guards.
            result.update(
                {
                    "outcome": "observed",
                    "ownership_retained": True,
                    "observation": self._capture(record),
                }
            )
        return result

    def _update_notes(
        self, binding: tuple[str, str], request: dict[str, Any], operation: dict[str, Any]
    ) -> dict[str, Any]:
        record = self._bindings.get(binding)
        if record is None:
            raise Refusal("RecoveryUnavailable: managed native handles were not retained")
        self._require_current_group(record)
        self._devices.verify_retained_chain(record)
        self._mixer.verify_retained_mixer(record)
        before = self._capture(record)
        if (
            request["expected_content_fingerprint"] != record.get("content_fingerprint")
            or request["expected_content_fingerprint"] != before["content_fingerprint"]
            or before["note_identity_fingerprint"] != record.get("note_identity_fingerprint")
        ):
            raise Refusal("Managed content/note identity drift: preserve user edits")
        self._handler._step_clip_interval(record["clip"], idle=True)
        if (
            record["track"].arm is not False
            or record["track"].implicit_arm is not False
            or record["track"].is_frozen is not False
        ):
            raise Refusal("Managed Track must be unarmed and unfrozen")
        proposed = _proposed_notes(
            before["note_identity"], request["changes"], float(record["clip"].end_marker)
        )
        requested_ids = {change["note_id"] for change in request["changes"]}
        if not requested_ids <= record.get("owned_note_ids", set()):
            raise Refusal("Managed note identities are not retained insertion identities")
        guard_note_response_capacity(operation, before, len(before["note_identity"]["notes"]))
        clip = record["clip"]
        if not all(
            callable(getattr(clip, name, None))
            for name in ("get_notes_by_id", "apply_note_modifications")
        ):
            raise Refusal("Native Python note modification API is unavailable")
        # This vector contains actual existing MidiNote objects, not new-note
        # specifications. Native expression and other unexposed fields stay host-owned.
        native_notes = clip.get_notes_by_id(tuple(sorted(requested_ids)))
        actual = self._handler._midi_notes_dictionary(native_notes)["notes"]
        expected = [
            note for note in before["note_identity"]["notes"] if note["note_id"] in requested_ids
        ]
        if _digest(sorted(actual, key=lambda note: note["note_id"])) != _digest(expected):
            raise Refusal("Managed native note selection changed before mutation")
        # Validate retained identities and idle state again immediately before
        # the first setter. Reservation is already durable in the bridge journal.
        final = self._capture(record)
        if (
            request["document_token"] != self._document_token
            or final["content_fingerprint"] != before["content_fingerprint"]
            or final["note_identity_fingerprint"] != before["note_identity_fingerprint"]
        ):
            raise Refusal("Managed native context/population changed before mutation")
        self._handler._step_clip_interval(clip, idle=True)
        if record["track"].arm is not False or record["track"].implicit_arm is not False:
            raise Refusal("Managed Track became armed before mutation")
        check_native_peer()
        operation["native_mutation_started"] = True
        changes = {change["note_id"]: change for change in request["changes"]}
        for note in native_notes:
            for name in changes[note.note_id]["updates"]:
                native_call(setattr, note, name, proposed[note.note_id][name])
        native_call(clip.apply_note_modifications, native_notes)
        result = self._seal(record)
        after = {note["note_id"]: note for note in result["note_identity"]["notes"]}
        previous = {note["note_id"]: note for note in before["note_identity"]["notes"]}
        result["note_update"] = {
            "before_manifest": before["manifest"],
            "before_note_identity": before["note_identity"],
            "before_note_identity_fingerprint": before["note_identity_fingerprint"],
            "notes_submitted": len(requested_ids),
            "observed_updates_match_request": all(
                note_id in after and _digest(after[note_id]) == _digest(proposed[note_id])
                for note_id in requested_ids
            ),
            "untouched_notes_preserved": all(
                note_id in after and _digest(note) == _digest(after[note_id])
                for note_id, note in previous.items()
                if note_id not in requested_ids
            ),
            "note_ids_preserved": set(previous) == set(after),
        }
        return result

    def _revise_population(
        self, binding: tuple[str, str], request: dict[str, Any], operation: dict[str, Any]
    ) -> dict[str, Any]:
        record = self._bindings.get(binding)
        if record is None:
            raise Refusal("RecoveryUnavailable: managed native handles were not retained")
        if record.get(
            "authority_origin"
        ) == "explicit_adoption" and "note_population_updates" not in record.get(
            "allowed_domains", ()
        ):
            raise Refusal(
                "PopulationAuthorityUnavailable: explicit adoption did not grant population revision"
            )
        before = self._require_in_place_guard(record, request["expected_content_fingerprint"])
        proposed = _proposed_population(
            before["note_identity"], request, float(record["clip"].end_marker)
        )
        changed = {c["note_id"]: c for c in request["changes"]}
        deleted = {d["note_id"] for d in request["deletions"]}
        if not (set(changed) | deleted) <= record.get("owned_note_ids", set()):
            raise Refusal("Managed note identities are not retained insertion identities")
        clip = record["clip"]
        methods: list[str] = []
        if changed:
            methods.extend(("get_notes_by_id", "apply_note_modifications"))
        if deleted:
            methods.append("remove_notes_by_id")
        if request["additions"]:
            methods.append("add_new_notes")
            # Construct and validate actual Python specifications before any native mutation.
            import Live

            specifications = [
                Live.Clip.MidiNoteSpecification(**a["note"]) for a in request["additions"]
            ]
        else:
            specifications = []
        if not all(callable(getattr(clip, name, None)) for name in methods):
            raise Refusal("Native Python population revision API unavailable")
        guard_note_response_capacity(
            operation, before, len(proposed) + len(specifications), population=True
        )
        selected = clip.get_notes_by_id(tuple(sorted(changed))) if changed else []
        selected_values = self._handler._midi_notes_dictionary(selected)["notes"] if changed else []
        expected_selected = [n for n in before["note_identity"]["notes"] if n["note_id"] in changed]
        if _digest(sorted(selected_values, key=lambda n: n["note_id"])) != _digest(
            expected_selected
        ):
            raise Refusal("Managed native selected-note identity changed")
        final = self._require_in_place_guard(record, request["expected_content_fingerprint"])
        if (
            request["document_token"] != self._document_token
            or final["note_identity_fingerprint"] != before["note_identity_fingerprint"]
        ):
            raise Refusal("Managed native context/population changed before mutation")
        progress: dict[str, Any] = {
            "started_calls": [],
            "returned_calls": [],
            "returned_added_note_ids": [],
        }
        operation["progress"] = progress
        previous = {n["note_id"]: n for n in before["note_identity"]["notes"]}
        retained = {i: n for i, n in previous.items() if i not in deleted}

        def start(name: str) -> None:
            check_native_peer()
            operation["native_mutation_started"] = True
            progress["started_calls"].append(name)

        def require_population(expected: dict[int, Any]) -> None:
            observed = self._capture(record)
            actual = {n["note_id"]: n for n in observed["note_identity"]["notes"]}
            # All finite non-note evidence must remain exact; coverage is not opaque completeness.
            manifest = copy.deepcopy(observed["manifest"])
            manifest["notes"] = before["manifest"]["notes"]
            if (
                not observed["note_identity"]["entire_clip_population_observed"]
                or _digest(manifest) != before["content_fingerprint"]
                or _digest([actual[i] for i in sorted(actual)])
                != _digest([expected[i] for i in sorted(expected)])
            ):
                raise Refusal(
                    "Managed population intermediate readback mismatch; no further native writes"
                )

        if deleted:
            start("remove_notes_by_id")
            native_call(clip.remove_notes_by_id, tuple(sorted(deleted)))
            progress["returned_calls"].append("remove_notes_by_id")
            require_population(retained)
        if changed:
            start("apply_note_modifications")
            for note in selected:
                for name in changed[note.note_id]["updates"]:
                    native_call(setattr, note, name, proposed[note.note_id][name])
            native_call(clip.apply_note_modifications, selected)
            progress["returned_calls"].append("apply_note_modifications")
            require_population(proposed)
        added_ids = []
        if specifications:
            start("add_new_notes")
            added_ids = list(native_call(clip.add_new_notes, specifications))
            progress["returned_calls"].append("add_new_notes")
            progress["returned_added_note_ids"] = added_ids
            if (
                len(added_ids) != len(specifications)
                or len(set(added_ids)) != len(added_ids)
                or any(type(i) is not int or not -(1 << 31) <= i < (1 << 31) for i in added_ids)
                or set(added_ids) & set(previous)
            ):
                raise Refusal("Native insertion IDs are invalid, incomplete or reused")
            record.setdefault("possible_created_note_ids", set()).update(added_ids)
        result = self._capture(record)
        after = {n["note_id"]: n for n in result["note_identity"]["notes"]}
        associations = []
        remaining = set(added_ids)
        additions_match = True
        # Build actual values once; repeated full-population matching would
        # monopolize Live's main thread at otherwise admitted populations.
        # Full typed canonical bytes close hash collisions and preserve ambiguity.
        by_value: dict[bytes, dict[bytes, set[int]]] = {}
        for note_id in remaining:
            if note_id in after:
                canonical = _canonical_bytes(_semantic_note(after[note_id]))
                by_value.setdefault(hashlib.sha256(canonical).digest(), {}).setdefault(
                    canonical, set()
                ).add(note_id)
        for addition in request["additions"]:
            canonical = _canonical_bytes(_semantic_note(addition["note"]))
            matches = by_value.get(hashlib.sha256(canonical).digest(), {}).get(canonical, set())
            if len(matches) != 1:
                additions_match = False
                continue
            note_id = matches.pop()
            remaining.remove(note_id)
            associations.append({"note_key": addition["note_key"], "note_id": note_id})
        result["note_population_update"] = {
            "before_manifest": before["manifest"],
            "before_note_identity": before["note_identity"],
            "before_note_identity_fingerprint": before["note_identity_fingerprint"],
            "changes_submitted": len(changed),
            "deletions_submitted": len(deleted),
            "additions_submitted": len(specifications),
            "returned_added_note_ids": added_ids,
            "addition_associations": associations,
            "observed_changes_match_request": all(
                i in after and _digest(after[i]) == _digest(proposed[i]) for i in changed
            ),
            "observed_deletions_absent": not deleted & set(after),
            "observed_additions_match_request": additions_match and not remaining,
            "untouched_notes_preserved": all(
                i in after and _digest(n) == _digest(after[i])
                for i, n in retained.items()
                if i not in changed
            ),
            "retained_note_ids_preserved": set(retained) <= set(after),
            "observed_population_cardinality_match": len(after)
            == len(proposed) + len(specifications),
        }
        # Full result capacity is checked before accepting a new guard. Partial failures retain handles.
        guard_managed_response_capacity(operation, result)
        record["owned_note_ids"].difference_update(deleted)
        record["owned_note_ids"].update(association["note_id"] for association in associations)
        supplement = result["note_population_update"]
        result = self._seal(record)
        result["note_population_update"] = supplement
        return result

    def _create(
        self,
        song: Any,
        binding: tuple[str, str],
        request: dict[str, Any],
        operation: dict[str, Any],
    ) -> dict[str, Any]:
        retained = self._bindings.get(binding)
        if retained is not None and "content_fingerprint" in retained:
            self._require_track(request)
            raise Refusal("Managed binding already exists; observe/update rather than create again")
        if retained is not None:
            if self._has_track(retained):
                raise Refusal(f"RecoveryUnavailable: {self._partial_remedy(retained)}")
            del self._bindings[binding]
        track_tag, clip_tag = self._tags(*binding)
        if any(
            track.name == track_tag
            or any(slot.has_clip and slot.clip.name == clip_tag for slot in track.clip_slots)
            for track in song.tracks
        ):
            raise Refusal(
                "RecoveryUnavailable: persisted logical tags exist but native ownership handles are "
                f"missing; adopt the Part, or delete its Track '{track_tag}' and create it again"
            )
        if not song.scenes:
            raise Refusal(
                "Managed creation requires existing Scene0; no global Scene content is changed"
            )
        guard_creation_response_capacity(operation)
        before = tuple(song.tracks)
        check_native_peer()
        operation["native_mutation_started"] = True
        try:
            native_call(song.create_midi_track, -1)
        finally:
            created = [
                track for track in song.tracks if not any(self._same(track, old) for old in before)
            ]
            if len(created) == 1:
                # Capture even when the host raises after creating the Track.
                self._bindings[binding] = {
                    "track": created[0],
                    "slot": None,
                    "clip": None,
                    "track_tag": track_tag,
                    "clip_tag": clip_tag,
                }
        record = self._bindings.get(binding)
        if record is None or len(song.tracks) != len(before) + 1:
            raise Refusal("Native Track creation did not yield one unique new identity")
        native_call(setattr, record["track"], "name", track_tag)
        native_call(setattr, record["track"], "arm", False)
        native_call(setattr, record["track"], "implicit_arm", False)
        record["slot"] = record["track"].clip_slots[0]
        try:
            self._fill_clip(record, request, operation)
        except GrooveUnavailable as error:
            self._remove_created_track(song, binding, before, operation, error)
            raise
        self._devices.retain_created_track_authority(record)
        self._mixer.retain_created_track_authority(record)
        return self._seal(record)

    def _remove_created_track(
        self,
        song: Any,
        binding: tuple[str, str],
        before: tuple[Any, ...],
        operation: dict[str, Any],
        cause: Exception,
    ) -> None:
        """Take back only the Track this call made, so a forced groove is a plain decline.

        Live runs this whole call on its main thread, so the Track holds nothing of the
        user's. Unless the exact earlier Track list returns, the partial state is retained.
        """
        track = self._bindings[binding]["track"]
        tracks = tuple(song.tracks)
        others = [item for item in tracks if not self._same(item, track)]
        if len(tracks) != len(before) + 1 or not self._same_tracks(others, before):
            return
        index = next(i for i, item in enumerate(tracks) if self._same(item, track))
        try:
            native_call(song.delete_track, index)
        except Exception as error:
            raise Refusal(f"{cause}. The new Track could not be removed: {error}") from error
        if self._same_tracks(tuple(song.tracks), before):
            del self._bindings[binding]
            operation["native_mutation_started"] = False

    def _same_tracks(self, first: Any, second: Any) -> bool:
        return len(first) == len(second) and all(map(self._same, first, second))

    def _fill_clip(
        self, record: dict[str, Any], request: dict[str, Any], operation: dict[str, Any]
    ) -> None:
        try:
            native_call(record["slot"].create_clip, float(request["clip_end"]))
        finally:
            if record["slot"].has_clip:
                record["clip"] = record["slot"].clip
        clip = record["clip"]
        if clip is None:
            raise Refusal("Native Clip creation did not return an occupied slot")
        native_call(assign_property, clip, "groove", None)
        native_call(setattr, clip, "name", record["clip_tag"])
        native_call(setattr, clip, "looping", False)
        native_call(setattr, clip, "start_marker", 0.0)
        native_call(setattr, clip, "end_marker", float(request["clip_end"]))
        native_call(setattr, clip, "signature_numerator", request["signature_numerator"])
        native_call(setattr, clip, "signature_denominator", request["signature_denominator"])
        native_call(setattr, clip, "launch_mode", 0)
        native_call(setattr, clip, "launch_quantization", 1)
        native_call(setattr, clip, "legato", False)
        native_call(setattr, clip, "velocity_amount", 0.0)
        native_call(setattr, clip, "muted", False)
        record["requested_clip"] = {
            "end_marker": float(request["clip_end"]),
            "loop_end": float(request["clip_end"]),
            "signature_numerator": request["signature_numerator"],
            "signature_denominator": request["signature_denominator"],
        }
        record["requested_notes"] = [
            {
                name: (value if name in ("pitch", "mute") else float(value))
                for name, value in note.items()
            }
            for note in request["notes"]
        ]
        record["owned_note_ids"] = set()
        # Newly measurable native metadata cannot be presumed before creating the
        # Track/Clip. Retain those actual partial handles if this late check fails;
        # known note populations are already checked before Track creation.
        guard_creation_response_capacity(operation, self._capture(record))
        if request["notes"]:
            record["owned_note_ids"] = set(self._handler._add_new_notes(clip, request["notes"]))

    def _seal(
        self, record: dict[str, Any], authorized_device_change: bool = False
    ) -> dict[str, Any]:
        result = self._capture(record)
        self._mixer.seal(record, result)
        self._devices.seal(record, result, authorized_device_change=authorized_device_change)
        record["content_fingerprint"] = result["content_fingerprint"]
        record["note_identity_fingerprint"] = result["note_identity_fingerprint"]
        result["track_tag"] = record["track_tag"]
        result["clip_tag"] = record["clip_tag"]
        if "requested_notes" in record:
            requested = sorted(record["requested_notes"], key=_note_key)
            result["observed_notes_match_request"] = _digest(requested) == _digest(
                result["manifest"]["notes"]
            )
            result["observed_clip_properties_match_request"] = all(
                result["manifest"]["clip"][name] == value
                for name, value in record["requested_clip"].items()
            )
        return result

    def _rebind(
        self, song: Any, binding: tuple[str, str], request: dict[str, Any]
    ) -> dict[str, Any]:
        if binding in self._bindings and self._has_track(self._bindings[binding]):
            raise Refusal("Managed binding already retains native identities")
        track_tag, clip_tag = self._tags(*binding)
        tracks = [track for track in song.tracks if track.name == track_tag]
        if len(tracks) != 1:
            raise Refusal("RecoveryUnavailable: persisted Track tag is absent or ambiguous")
        slots = [
            slot for slot in tracks[0].clip_slots if slot.has_clip and slot.clip.name == clip_tag
        ]
        if len(slots) != 1:
            raise Refusal("RecoveryUnavailable: persisted Clip tag is absent or ambiguous")
        record = {
            "track": tracks[0],
            "slot": slots[0],
            "clip": slots[0].clip,
            "track_tag": track_tag,
            "clip_tag": clip_tag,
        }
        result = self._capture(record)
        if not result["content_boundary_complete"]:
            raise Refusal("RecoveryUnavailable: " + "; ".join(result["unavailable_reasons"]))
        if _digest(result["manifest"]) != _digest(request["expected_manifest"]):
            raise Refusal("RecoveryUnavailable: complete persisted content did not exactly match")
        self._handler._step_clip_interval(record["clip"], idle=True)
        if record["track"].arm is not False or record["track"].implicit_arm is not False:
            raise Refusal("RecoveryUnavailable: recovered Track must be unarmed")
        self._bindings[binding] = record
        return self._seal(record)
