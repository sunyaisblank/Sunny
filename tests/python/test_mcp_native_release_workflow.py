"""A Part whose Live objects are gone can be released and created again.

Every dead end starts from the real server, the real bridge and the durable history.
"""

from __future__ import annotations

import copy
import json

import pytest
from ledger_records import read_ledger
from live_model import Clip, ClipSlot, MidiNoteSpecification, Song, Track
from test_mcp_native_device_workflow import _source, _timbre
from test_mcp_native_effect_workflow import effect_workflow as effect_workflow
from test_mcp_native_envelope_revision_workflow import _approved as _replace_lane
from test_mcp_native_envelope_revision_workflow import _preview as _preview_lane
from test_mcp_native_mixer_workflow import _create_source
from test_mcp_native_mixer_workflow import mixer_workflow as mixer_workflow
from test_mcp_native_recovery_workflow import _adopt, _preview, copy_document
from test_mcp_native_routing_workflow import _aux, _routing_apply, _routing_preview
from test_mcp_native_routing_workflow import routing_workflow as routing_workflow
from test_mcp_native_song_settings_workflow import (
    _second_create,
    _second_project,
    _song_apply,
    _song_preview,
)
from test_mcp_native_song_settings_workflow import song_workflow as song_workflow
from test_mcp_note_population_workflow import _events, _insert
from test_mcp_realization_workflow import (
    _author,
    _literal_notes,
    _ok,
    _realize,
    _revision,
)
from test_mcp_realization_workflow import native_workflow as native_workflow

CREATE = "project_realization_create"
PREVIEW = "project_realization_preview_release"
RELEASE = "project_realization_release"
NOTES = [(60, 0.0, 1.0, 80.0), (67, 2.0, 0.5, 72.0)]


def _release(client, preview, explicit=True):
    return client.call(
        RELEASE,
        score_id=1,
        part_id=1,
        expected_project_revision=_revision(client),
        preview=preview,
        explicit_release=explicit,
    )


def _plan(client, **part):
    return client.call(
        "project_realization_plan",
        score_id=1,
        expected_project_revision=_revision(client),
        parts=[{"part_id": 1, **part}],
        routing=[],
    )


def _sunny_tracks(workflow):
    return [track for track in workflow.live.song.tracks if track.name.startswith("Sunny|")]


def _notes(track):
    return [note[1:] for note in _literal_notes(track.clip_slots[0].clip)]


def _attempts(workflow):
    return read_ledger(workflow.history_ledger())["attempts"]


def _names_release(refusal):
    return refusal.get("release_available") is True and PREVIEW in (
        refusal.get("error") or refusal.get("message")
    )


def _shift(client, workflow):
    _ok(
        client,
        "score_transpose",
        score_id=1,
        region={"start_bar": 1, "end_bar": 1},
        interval={"chromatic": 2, "diatonic": 1},
    )
    _ok(client, "workspace_save", path=workflow.server_workspace)


def _fail_to_create(workflow, monkeypatch):
    def refuse(song, index=-1):
        raise RuntimeError("Live has no room for another Track")

    with monkeypatch.context() as patch:
        patch.setattr(Song, "create_midi_track", refuse)
        with workflow.process() as client:
            return _realize(client, CREATE)


def _lose(workflow, how, monkeypatch):
    """Create the Part, then lose its Live objects; return the original attempt."""
    with workflow.process() as client:
        _author(client, workflow)
    empty = copy_document(workflow)
    if how == "create_raised":
        return _fail_to_create(workflow, monkeypatch)
    if how == "never_sent":
        workflow.drop_next_request = "sunny_managed_create_clip"
    if how == "lost_reply_then_unsaved":
        workflow.drop_next_reply = "sunny_managed_create_clip"
    with workflow.process() as client:
        created = _realize(client, CREATE)
    if how in ("unsaved", "lost_reply_then_unsaved"):
        workflow.restart_live(empty)
    elif how == "deleted":
        workflow.main_thread.call(lambda: workflow.live.song.delete_track(1))
    elif how == "deleted_and_saved":
        saved = copy_document(workflow)
        saved.delete_track(1)
        workflow.restart_live(saved)
    return created


@pytest.mark.parametrize(
    "how",
    [
        "unsaved",
        "deleted_and_saved",
        "deleted",
        "create_raised",
        "never_sent",
        "lost_reply_then_unsaved",
    ],
)
def test_every_dead_end_ends_in_one_new_track(native_workflow, monkeypatch, how):  # noqa: F811
    """The refusal names the release, the release opens creation, and nothing is forgotten."""
    workflow = native_workflow
    original = _lose(workflow, how, monkeypatch)
    assert _sunny_tracks(workflow) == []
    with workflow.process() as client:
        for refusal in (_realize(client, CREATE), _plan(client)):
            assert refusal["success"] is False
            assert how == "deleted" or _names_release(refusal), refusal
        assert _names_release(_realize(client, CREATE))
        reconciled = client.call("project_realization_reconcile", attempt_id=original["attempt_id"])
        if reconciled["receipt"]["outcome"] not in ("acknowledged", "declined"):
            assert how == "unsaved" or _names_release(reconciled), reconciled
        history = _attempts(workflow)
        previewed = _realize(client, PREVIEW)
        assert previewed["success"], previewed
        assert previewed["authority_granted"] is False
        assert previewed["preview"]["look_alikes"] == []
        assert "saved copy" in previewed["scope_limit"]
        assert _attempts(workflow) == history
    with workflow.process() as client:  # The server restarts between preview and approval.
        assert _release(client, previewed["preview"], explicit=False)["success"] is False
        released = _release(client, previewed["preview"])
        assert released["success"] and released["history_saved"], released
        assert released["receipt"]["journal"]["native_mutation_started"] is False
        assert released["receipt"]["journal"]["result"] == {
            "approved_release": previewed["preview"]
        }
        assert "saved copy" in released["scope_limit"]
        assert _sunny_tracks(workflow) == []
        again = _realize(client, PREVIEW)
        assert again["success"] is False and "create" in again["error"]
    with workflow.process() as client:  # And again after the release.
        assert _plan(client)["plan"]["parts"][0]["clip_action"] == "create"
        created = _realize(client, CREATE)
        assert created["success"], created
        (track,) = _sunny_tracks(workflow)
        assert _notes(track) == NOTES
        assert _realize(client, CREATE)["state"] == "existing_attempt"
        _shift(client, workflow)
        assert _realize(client, "project_realization_update")["success"]
        assert [note[0] for note in _notes(track)] == [62, 69]
        kept = _attempts(workflow)
        assert [entry for entry in kept if entry in history] == history
        inspected = _ok(client, "project_realization_inspect", attempt_id=original["attempt_id"])
        assert inspected["attempt_id"] == original["attempt_id"]


@pytest.mark.parametrize(
    ("boundary", "remedy"),
    [
        ("healthy", "inspect"),
        ("lost_reply", "reconcile"),
        ("partial", "Delete the Track"),
        ("saved_and_reopened", "adopt"),
        ("stray_clip", "rename the Clip"),
    ],
)
def test_release_is_refused_while_something_better_works(
    native_workflow,  # noqa: F811
    monkeypatch,
    boundary,
    remedy,
):
    """The refusal points to the remedy, and no answer offers a release that cannot work."""
    workflow = native_workflow
    with workflow.process() as client:
        _author(client, workflow)
        if boundary == "lost_reply":
            workflow.drop_next_reply = "sunny_managed_create_clip"
        if boundary == "partial":
            with monkeypatch.context() as patch:
                patch.setattr(
                    ClipSlot,
                    "create_clip",
                    lambda slot, length: (_ for _ in ()).throw(RuntimeError("No Clip")),
                )
                _realize(client, CREATE)
        else:
            _realize(client, CREATE)
    if boundary in ("saved_and_reopened", "stray_clip"):
        reopened = copy_document(workflow)
        if boundary == "stray_clip":
            reopened.tracks[1].name = "My piano"
        workflow.restart_live(reopened)
    with workflow.process() as client:
        before = _attempts(workflow)
        refused = _realize(client, PREVIEW)
        assert refused["success"] is False and remedy in refused["error"], refused
        for answer in (_realize(client, CREATE), _plan(client)):
            assert PREVIEW not in json.dumps(answer), answer
        assert remedy in json.dumps(_realize(client, CREATE))
        assert _attempts(workflow) == before


def test_a_partial_track_is_deleted_released_and_created(native_workflow, monkeypatch):  # noqa: F811
    """The remedy for a creation that stopped halfway leads to a working Part."""
    workflow = native_workflow
    with workflow.process() as client:
        _author(client, workflow)
        with monkeypatch.context() as patch:
            patch.setattr(
                ClipSlot,
                "create_clip",
                lambda slot, length: (_ for _ in ()).throw(RuntimeError("No Clip")),
            )
            assert _realize(client, CREATE)["success"] is False
        workflow.main_thread.call(lambda: workflow.live.song.delete_track(1))
        assert _names_release(_realize(client, CREATE))
        assert _release(client, _realize(client, PREVIEW)["preview"])["success"]
        assert _realize(client, CREATE)["success"]
    (track,) = _sunny_tracks(workflow)
    assert _notes(track) == NOTES


@pytest.mark.parametrize(
    ("owner", "member", "unreadable"),
    [
        (Track, "take_lanes", property(lambda self: iter(()))),
        (Track, "arrangement_clips", property(lambda self: None)),
        (Clip, "get_all_notes_extended", lambda self: None),
    ],
    ids=["take_lanes", "arrangement_clips", "notes"],
)
def test_what_cannot_be_read_prevents_release(
    native_workflow,  # noqa: F811
    monkeypatch,
    owner,
    member,
    unreadable,
):
    """The Part's objects may be exactly where Sunny cannot look."""
    workflow = native_workflow
    _lose(workflow, "unsaved", monkeypatch)

    def add_clip():
        workflow.live.song.create_midi_track(-1)
        workflow.live.song.tracks[-1].clip_slots[0].create_clip(4.0)

    workflow.main_thread.call(add_clip)
    with workflow.process() as client:
        with monkeypatch.context() as patch:
            patch.setattr(owner, member, unreadable)
            refused = _realize(client, PREVIEW)
        assert refused["success"] is False and "preview" not in refused
        assert "cannot be read" in json.dumps(refused)
        assert _realize(client, PREVIEW)["success"] is True


def test_look_alikes_are_listed_and_do_not_prevent_release(native_workflow, monkeypatch):  # noqa: F811
    """A similar name or the same notes may be the old Part; only the user can tell."""
    workflow = native_workflow
    _lose(workflow, "unsaved", monkeypatch)
    song = workflow.live.song

    def resemble():
        song.create_midi_track(-1)
        song.create_midi_track(-1)
        song.create_midi_track(-1)
        named, same, other = song.tracks[1:]
        named.name = "Grand PIANO"
        same.name = "Sketch"
        same.clip_slots[0].create_clip(4.0)
        clip = same.clip_slots[0].clip
        clip.name = "Idea"
        clip.add_new_notes(
            [
                MidiNoteSpecification(pitch=60, start_time=0.0, duration=1.0, velocity=20.0),
                MidiNoteSpecification(pitch=40, start_time=1.0, duration=1.0, velocity=20.0),
            ]
        )
        other.name = "Bass"
        other.clip_slots[0].create_clip(4.0)

    workflow.main_thread.call(resemble)
    with workflow.process() as client:
        preview = _realize(client, PREVIEW)["preview"]
        assert preview["look_alike_count"] == 2
        named, same = preview["look_alikes"]
        assert (named["track_name"], named["location"], named["reasons"]) == (
            "Grand PIANO",
            "track",
            ["part_name"],
        )
        assert (same["track_name"], same["clip_name"], same["reasons"]) == (
            "Sketch",
            "Idea",
            ["notes"],
        )
        assert (same["matching_notes"], same["note_count"]) == (1, 2)
        assert _release(client, preview)["success"]
        assert _realize(client, CREATE)["success"]
    assert [track.name for track in song.tracks[1:4]] == ["Grand PIANO", "Sketch", "Bass"]
    assert len(_sunny_tracks(workflow)) == 1


@pytest.mark.parametrize("change", ["set", "part", "history", "session", "altered", "reused"])
def test_approval_needs_the_exact_previewed_state(native_workflow, monkeypatch, change):  # noqa: F811
    """Whatever changed after the preview, the Part stays bound and nothing is released."""
    workflow = native_workflow
    original = _lose(workflow, "lost_reply_then_unsaved", monkeypatch)
    with workflow.process() as client:
        preview = _realize(client, PREVIEW)["preview"]
        if change == "set":
            workflow.main_thread.call(lambda: workflow.live.song.create_midi_track(-1))
        elif change == "part":
            _shift(client, workflow)
        elif change == "history":
            answer = _ok(client, "project_realization_reconcile", attempt_id=original["attempt_id"])
            assert answer["receipt"]["outcome"] == "unknown_epoch"
        elif change == "altered":
            preview = copy.deepcopy(preview)
            preview["tracks_examined"] += 1
        elif change == "reused":
            workflow.main_thread.call(lambda: workflow.live.song.create_midi_track(-1))
            assert _release(client, preview)["success"] is False
            workflow.main_thread.call(lambda: workflow.live.song.delete_track(1))
    if change == "session":
        workflow.restart_live(copy_document(workflow))
    with workflow.process() as client:
        refused = _release(client, preview)
        assert refused["success"] is False
        assert "preview" in json.dumps(refused), refused
        assert _realize(client, CREATE)["success"] is False
        fresh = _realize(client, PREVIEW)
        assert _release(client, fresh["preview"])["success"]
        assert _realize(client, CREATE)["success"]
    assert len(_sunny_tracks(workflow)) == 1


@pytest.mark.parametrize("lost", ["reply", "request", "reply_and_live"])
def test_an_interrupted_release_gives_up_nothing_by_itself(native_workflow, monkeypatch, lost):  # noqa: F811
    """Only a confirmed release counts; an unconfirmed one is reconciled or made again."""
    workflow = native_workflow
    _lose(workflow, "unsaved", monkeypatch)
    with workflow.process() as client:
        preview = _realize(client, PREVIEW)["preview"]
        if lost == "request":
            workflow.drop_next_request = "sunny_managed_release_binding"
        else:
            workflow.drop_next_reply = "sunny_managed_release_binding"
        uncertain = _release(client, preview)
        assert uncertain["success"] is False and uncertain["history_saved"], uncertain
    if lost == "reply_and_live":
        workflow.restart_live(copy_document(workflow))
    with workflow.process() as client:
        refused = _realize(client, CREATE)
        assert refused["success"] is False, refused
        if lost == "reply":
            assert uncertain["attempt_id"] in refused["message"], refused
            assert "reconcile" in refused["message"]
            reconciled = _ok(
                client, "project_realization_reconcile", attempt_id=uncertain["attempt_id"]
            )
            assert reconciled["receipt"]["outcome"] == "acknowledged"
        else:
            assert _names_release(refused), refused
            assert _release(client, _realize(client, PREVIEW)["preview"])["success"]
        assert _realize(client, CREATE)["success"]
    assert len(_sunny_tracks(workflow)) == 1


def test_a_request_that_arrives_after_the_release_does_not_run(native_workflow, monkeypatch):  # noqa: F811
    """The bridge never executes an operation that a release has given up."""
    workflow = native_workflow
    original = _lose(workflow, "never_sent", monkeypatch)
    with workflow.process() as client:
        preview = _realize(client, PREVIEW)["preview"]
        assert preview["operations"] == [
            {"operation_id": original["attempt_id"], "outcome": "unknown_operation"}
        ]
        assert _release(client, preview)["success"]
        (attempt,) = (
            entry
            for entry in _attempts(workflow)
            if entry["intent"]["attempt_id"] == original["attempt_id"]
        )
        late = attempt["intent"]["prepared"]["request"]["args"]
        registry = workflow.surface._managed_registry
        bridge = type(registry).dispatch.__get__(registry)
        with pytest.raises(RuntimeError, match="given up when its Part was released"):
            workflow.main_thread.call(lambda: bridge("sunny_managed_create_clip", late))
        assert _sunny_tracks(workflow) == []
        assert _realize(client, CREATE)["success"]
    assert len(_sunny_tracks(workflow)) == 1


@pytest.mark.parametrize("edited", [False, True])
def test_another_saved_copy_is_never_written_without_a_decision(
    native_workflow,  # noqa: F811
    monkeypatch,
    edited,
):
    """The copy still holds the released Track; Sunny asks there and keeps the new one apart."""
    workflow = native_workflow
    with workflow.process() as client:
        _author(client, workflow)
    empty = copy_document(workflow)
    with workflow.process() as client:
        assert _realize(client, CREATE)["success"]
    old_copy = copy_document(workflow)
    workflow.restart_live(empty)
    with workflow.process() as client:
        assert _release(client, _realize(client, PREVIEW)["preview"])["success"]
        if edited:
            _shift(client, workflow)
        assert _realize(client, CREATE)["success"]
    workflow.restart_live(old_copy)
    (old,) = _sunny_tracks(workflow)
    with workflow.process() as client:
        for tool in (CREATE, "project_realization_update"):
            refused = _realize(client, tool)
            assert refused["success"] is False and "adopt" in json.dumps(refused), refused
            assert PREVIEW not in json.dumps(refused)
        assert _realize(client, PREVIEW)["success"] is False
        assert _notes(old) == NOTES and len(_sunny_tracks(workflow)) == 1
        preview = _preview(client)
        assert preview["eligible_for_explicit_adoption"] is not edited, preview
        assert _adopt(client, preview["preview"])["success"] is not edited
        assert _notes(old) == NOTES


def test_two_tracks_of_one_part_need_a_choice(native_workflow):  # noqa: F811
    """Adoption by position is refused while two Tracks claim to be the same Part."""
    workflow = native_workflow
    with workflow.process() as client:
        _author(client, workflow)
        assert _realize(client, CREATE)["success"]
    doubled = copy_document(workflow)
    doubled._tracks.append(copy_document(workflow).tracks[1])
    doubled.tracks[2]._song = doubled
    workflow.restart_live(doubled)
    with workflow.process() as client:
        refused = _preview(client)
        assert refused["success"] is False and "2 Tracks" in refused["error"], refused
        workflow.main_thread.call(lambda: setattr(doubled.tracks[2], "name", "Old piano"))
        assert _adopt(client, _preview(client)["preview"])["success"]


def test_released_part_can_still_be_adopted_when_its_track_returns(native_workflow, monkeypatch):  # noqa: F811
    """A copy opened after release but before creation leads to adoption, not to a second Track."""
    workflow = native_workflow
    with workflow.process() as client:
        _author(client, workflow)
    empty = copy_document(workflow)
    with workflow.process() as client:
        assert _realize(client, CREATE)["success"]
    old_copy = copy_document(workflow)
    workflow.restart_live(empty)
    with workflow.process() as client:
        assert _release(client, _realize(client, PREVIEW)["preview"])["success"]
    workflow.restart_live(old_copy)
    with workflow.process() as client:
        refused = _realize(client, CREATE)
        assert refused["success"] is False and "adopt" in json.dumps(refused)
        preview = _preview(client)
        assert preview["part_was_released"] is True
        assert _adopt(client, preview["preview"])["success"]
        _shift(client, workflow)
        assert _realize(client, "project_realization_update")["success"]
    assert len(_sunny_tracks(workflow)) == 1


def test_a_set_wide_approval_from_the_lost_session_does_not_block_creation(
    song_workflow,  # noqa: F811
    monkeypatch,
):
    """The released Part is the anchor with which Song settings are approved again."""
    workflow = song_workflow
    with workflow.process() as client:
        _author(client, workflow)
        _second_project(client)
        _ok(client, "workspace_save", path=workflow.server_workspace)
        empty = copy_document(workflow)
        assert _realize(client, CREATE)["success"]
        assert _song_apply(client, _song_preview(client))["success"]
    workflow.restart_live(empty)
    with workflow.process() as client:
        blocked = _plan(client)
        assert blocked["state"] == "set_wide_reconciliation_required", blocked
        assert "project_realization_preview_song_settings" in blocked["error"]
        assert _names_release(blocked), blocked
        assert _release(client, _realize(client, PREVIEW)["preview"])["success"]
        assert _second_create(client)["state"] == "set_wide_reconciliation_required"
        assert _realize(client, CREATE)["success"]
        assert _song_apply(client, _song_preview(client))["success"]
        assert _plan(client)["success"]
        assert _second_create(client)["success"]


def test_an_older_ledger_loads_and_receives_the_release(native_workflow, monkeypatch):  # noqa: F811
    """History written before releases existed gains one record; its own records stay."""
    workflow = native_workflow
    _lose(workflow, "unsaved", monkeypatch)
    path = workflow.history_ledger()
    text = path.read_text(encoding="utf-8")
    assert text.count('"schema_version":5,') == 1
    path.write_text(text.replace('"schema_version":5,', '"schema_version":4,'), encoding="utf-8")
    before = _attempts(workflow)
    with workflow.process() as client:
        assert _release(client, _realize(client, PREVIEW)["preview"])["success"]
        assert _realize(client, CREATE)["success"]
    after = _attempts(workflow)
    assert after[: len(before)] == before or [e for e in after if e in before] == before
    assert json.loads(path.read_bytes())["schema_version"] == 5
    assert len(after) == len(before) + 2


def _lane(client, workflow):
    _ok(
        client,
        "add_mix_automation",
        graph_id=1,
        target="channels[1].spatial.pan",
        interpolation=0,
        breakpoints=[{"bar": 1, "beat_num": 0, "beat_den": 1, "value": 0.5}],
    )
    _ok(client, "workspace_save", path=workflow.server_workspace)


def _author_lane(client):
    return client.call(
        "project_realization_author_mix_lane",
        score_id=1,
        part_id=1,
        expected_project_revision=_revision(client),
        lane_index=0,
    )


def test_a_released_part_receives_its_envelope_again(native_workflow):  # noqa: F811
    """The envelope went with the old Track, so history before the release does not count."""
    workflow = native_workflow
    with workflow.process() as client:
        _author(client, workflow)
        _lane(client, workflow)
        empty = copy_document(workflow)
        assert _realize(client, CREATE)["success"]
        assert _author_lane(client)["success"]
    workflow.restart_live(empty)
    with workflow.process() as client:
        assert _release(client, _realize(client, PREVIEW)["preview"])["success"]
        assert _realize(client, CREATE)["success"]
        assert _author_lane(client)["success"]


def test_plan_refuses_an_envelope_that_is_gone_and_the_replacement_writes_it(native_workflow):  # noqa: F811
    """Plan applies the history check of the later step, before anything is written."""
    workflow = native_workflow
    with workflow.process() as client:
        _author(client, workflow)
        _lane(client, workflow)
        assert _realize(client, CREATE)["success"]
        assert _author_lane(client)["success"]
        track = workflow.live.song.tracks[1]
        clip = track.clip_slots[0].clip
        workflow.main_thread.call(lambda: clip.clear_envelope(track.mixer_device.panning))
        assert _adopt(client, _preview(client)["preview"])["success"]
        refused = _plan(client, pan_lane={"lane_index": 0, "mode": "absent"})
        assert refused["success"] is False and '"replace"' in refused["error"], refused
        again = _author_lane(client)
        assert again["state"] == "existing_envelope_preserved"
        assert "project_realization_preview_mix_lane_replacement" in again["message"]
        accepted = _plan(client, pan_lane={"lane_index": 0, "mode": "replace"})
        assert accepted["success"], accepted
        assert _replace_lane(client, _preview_lane(client)["preview"])["success"]
        assert clip.automation_envelope(track.mixer_device.panning).value_at_time(1.0) == 0.5


@pytest.mark.parametrize("tool", ["project_realization_update", "lane"])
def test_an_old_binding_is_named_before_any_other_reason(native_workflow, tool):  # noqa: F811
    """After a Live restart the first problem is the old session, and adoption solves it."""
    workflow = native_workflow
    with workflow.process() as client:
        _author(client, workflow)
        _lane(client, workflow)
        assert _realize(client, CREATE)["success"]
        if tool != "lane":
            _shift(client, workflow)
    workflow.restart_live(copy_document(workflow))

    def attempt(client):
        return _author_lane(client) if tool == "lane" else _realize(client, tool)

    with workflow.process() as client:
        before = _attempts(workflow)
        refused = attempt(client)
        assert refused["success"] is False
        assert "earlier Live session" in refused["error"], refused
        assert "review and adopt the Part" in refused["error"], refused
        assert _attempts(workflow) == before
        if tool == "lane":
            assert _adopt(client, _preview(client)["preview"])["success"]
            assert attempt(client)["success"]


@pytest.mark.parametrize("remedy", ["undo", "score"])
def test_the_named_remedies_for_notes_edited_in_live_work(native_workflow, remedy):  # noqa: F811
    """Adoption alone refuses an edit; the message names what makes it possible."""
    workflow = native_workflow
    with workflow.process() as client:
        _author(client, workflow)
        assert _realize(client, CREATE)["success"]
        clip = workflow.live.song.tracks[1].clip_slots[0].clip
        clip._notes[1].velocity = 64.0
        for message in (
            _plan(client)["error"],
            _adopt(client, _preview(client)["preview"])["error"],
        ):
            assert "in the Score" in message and "ndo or redo the edit in Live" in message, message
        if remedy == "undo":
            clip._notes[1].velocity = 80.0
        else:
            event = _events(client)[0]["id"]
            _ok(client, "score_modify_note", score_id=1, event_id=event, velocity=64)
        assert _adopt(client, _preview(client)["preview"])["success"]
        assert _plan(client)["success"]
        _insert(client, "E", {"n": 1, "d": 4}, {"n": 1, "d": 8})
        assert _realize(client, "project_realization_update")["success"]


def test_devices_of_the_released_track_do_not_count_for_the_new_one(mixer_workflow):  # noqa: F811
    """Source authoring and saved device recovery start from the new creation."""
    workflow = mixer_workflow
    empty = copy_document(workflow)
    with workflow.process() as client:
        _create_source(client, workflow)
        _ok(client, "workspace_save", path=workflow.server_workspace)
    workflow.restart_live(empty)
    with workflow.process() as client:
        assert _release(client, _realize(client, PREVIEW)["preview"])["success"]
        assert _realize(client, CREATE)["success"]
        source = _source(client)
        authored = _timbre(client, source)
        assert authored["success"] and authored["source_insertion_requested"] is True, authored
        _ok(client, "workspace_save", path=workflow.server_workspace)
    workflow.restart_live(copy_document(workflow))
    with workflow.process() as client:
        assert _adopt(client, _preview(client)["preview"])["success"]
        recovered = _timbre(
            client,
            source,
            "project_realization_preview_device_adoption",
            device_projection_source="retained_verified_realization",
        )
        assert recovered["success"], recovered
        assert recovered["device_history_attempt"] == authored["attempt_id"]


def test_a_lost_return_is_adopted_again_through_the_released_part(routing_workflow):  # noqa: F811
    """Return creation from the lost session does not leave the project without a way on."""
    workflow = routing_workflow
    empty = copy_document(workflow)
    with workflow.process() as client:
        _create_source(client, workflow)
        aux = _aux(client)
        _ok(client, "workspace_save", path=workflow.server_workspace)
        made = _routing_apply(
            client,
            "create_return",
            _routing_preview(client, "create_return", aux_id=aux),
            aux_id=aux,
        )
        assert made["success"], made
    workflow.restart_live(empty)
    with workflow.process() as client:
        blocked = _plan(client)
        assert "adopt_return" in blocked["error"] and _names_release(blocked), blocked
        assert _release(client, _realize(client, PREVIEW)["preview"])["success"]
        assert _realize(client, CREATE)["success"]
        where = {"aux_id": aux, "return_index": 0}
        preview = _routing_preview(client, "adopt_return", **where)
        assert _routing_apply(client, "adopt_return", preview, **where)["success"]
        assert _plan(client)["success"]


def test_a_lost_part_that_was_removed_is_left_out(native_workflow):  # noqa: F811
    """A removed Part has nothing to create, so retirement does not offer a release."""
    workflow = native_workflow
    with workflow.process() as client:
        _author(client, workflow)
        empty = copy_document(workflow)
        assert _realize(client, CREATE)["success"]
        client.call("score_add_part", score_id=1, name="Organ", instrument_type=47)
        _ok(client, "score_remove_part", score_id=1, part_id=1)
        _ok(client, "workspace_save", path=workflow.server_workspace)
    workflow.restart_live(empty)
    with workflow.process() as client:
        refused = client.call(
            "project_realization_retire_part",
            score_id=1,
            part_id=1,
            expected_project_revision=_revision(client),
            explicit_mute_retirement=True,
        )
        assert refused["success"] is False and "leave it out" in refused["error"], refused
        assert refused["release_available"] is False and PREVIEW not in refused["error"]
