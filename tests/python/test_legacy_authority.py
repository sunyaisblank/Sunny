"""Independent schema literals and native identity models, without a Live host."""

from __future__ import annotations

import copy
import socket
from types import SimpleNamespace

import pytest
from live_model import Clip, CuePoint, DeviceParameter, LiveSet, Track, inject
from Sunny import legacy
from Sunny.handler import BRIDGE_PROTOCOL_VERSION, LomHandler
from Sunny.legacy import INTENT_KEYS, TOKEN_KEYS, valid_legacy_request
from Sunny.managed import ManagedRegistry, _canonical_bytes, _digest
from Sunny.native_control import PeerControl, peer_scope


@pytest.fixture
def target(monkeypatch, request):
    """Use actual authorizers on the source-observed model and an owned socket."""
    live = LiveSet(getattr(request, "param", (12, 3, 5)), midi_tracks=2, return_tracks=1).install(
        monkeypatch
    )
    registry = ManagedRegistry(live.surface)
    handler = LomHandler(live.surface, managed_registry=registry)
    registry.attach_handler(handler)
    left, right = socket.socketpair()
    peer = PeerControl(left)
    peer.phase("native")
    state = SimpleNamespace(live=live, registry=registry, handler=handler, peer=peer, remote=right)
    with peer_scope(peer):
        context = call(state, "sunny_managed_context")
        state.scope = {**context, "scope_id": None}
        scope = call(state, "sunny_legacy_scope", state.scope)
        assert scope["outcome"] == "ready", scope
        state.scope = {
            key: scope[key]
            for key in ("schema_version", "bridge_instance", "document_token", "scope_id")
        }
        state.revision = 0
        yield state
        registry._legacy.close()
    peer.close()
    left.close()
    right.close()


def call(target, name, value=None):
    """Require a valid native outer envelope; inner failure remains distinct."""
    response = target.live.song.finish(
        target.handler.handle(
            {
                "bridge_protocol_version": BRIDGE_PROTOCOL_VERSION,
                "type": "call",
                "path": "song",
                "name": name,
                "args": [] if value is None else [value],
            }
        )
    )
    assert response["success"], response
    return response["value"]


def intent(target, number=1, command=None):
    """Describe one immutable command in its original workflow and revision."""
    return {
        **target.scope,
        "workflow_id": "c" * 32,
        "operation_id": f"{number:032x}",
        "ordinal": number,
        "graph_revision": target.revision,
        "command": command or {"type": "set", "path": "song", "name": "tempo", "args": [140.0]},
    }


def token(request):
    """Retain original correlation fields for execute/query only."""
    return {
        **{key: value for key, value in request.items() if key != "command"},
        "fingerprint": _digest(request),
    }


def execute(target, request):
    """Prepare without setters, then execute once and retain its revision."""
    prepared = call(target, "sunny_legacy_prepare", request)
    assert prepared["outcome"] == "prepared", prepared
    result = call(target, "sunny_legacy_execute", token(request))
    if result["outcome"] == "acknowledged":
        target.revision = result["result"]["graph_revision"]
    return result


def test_literal_golden_sm1_and_closed_preparation(target):
    """Pin independently supplied bytes/types, not a self-generated expected hash."""
    literal = {
        "schema_version": 1,
        "bridge_instance": "b" * 32,
        "document_token": "d" * 32,
        "scope_id": "a" * 32,
        "workflow_id": "c" * 32,
        "operation_id": "e" * 32,
        "ordinal": 1,
        "graph_revision": 0,
        "command": {"type": "set", "path": "song", "name": "tempo", "args": [140.0]},
    }
    assert set(literal) == INTENT_KEYS
    assert len(_canonical_bytes(literal)) == 431
    assert _digest(literal) == "8e3e529fb67e726541d9c464e2a6a87208b4c7673b482805c21d15678e3e652c"
    integer = copy.deepcopy(literal)
    integer["command"]["args"] = [140]
    assert _digest(integer) != _digest(literal)
    assert valid_legacy_request("sunny_legacy_prepare", [literal])
    original = intent(target)
    prepared = call(target, "sunny_legacy_prepare", original)
    assert set(prepared) == TOKEN_KEYS | {
        "outcome",
        "native_mutation_started",
        "started_calls",
        "returned_calls",
        "result",
        "diagnostic",
        "error",
    }
    assert prepared["started_calls"] == 0 and not prepared["native_mutation_started"]
    assert target.live.song.tempo == 120.0
    acknowledged = call(target, "sunny_legacy_execute", token(original))
    assert acknowledged["outcome"] == "acknowledged"
    assert acknowledged["started_calls"] == acknowledged["returned_calls"] == 1
    assert acknowledged["result"]["value"] == {
        "property": "tempo",
        "requested": 140.0,
        "observed": 140.0,
    }
    assert call(target, "sunny_legacy_execute", token(original)) == acknowledged
    assert call(target, "sunny_legacy_operation", token(original)) == acknowledged


@pytest.mark.parametrize(
    "change",
    [
        lambda value: value.update(extra=True),
        lambda value: value.pop("command"),
        lambda value: value.update(schema_version=True),
        lambda value: value.update(schema_version=1.0),
        lambda value: value.update(ordinal=0),
        lambda value: value.update(ordinal=4097),
        lambda value: value.update(graph_revision=False),
        lambda value: value.update(scope_id="A" * 32),
        lambda value: value["command"].update(bridge_protocol_version=47),
        lambda value: value["command"].update(name="sunny_legacy_execute"),
        lambda value: value["command"].update(name="sunny_managed_context"),
        lambda value: value["command"].update(path="song//"),
    ],
)
def test_malformed_closed_intents_do_not_reserve_or_mutate(target, change):
    """Malformed literals never consume shared operation IDs or setter phases."""
    request = intent(target)
    change(request)
    assert not valid_legacy_request("sunny_legacy_prepare", [request])
    response = target.handler.handle(
        {
            "bridge_protocol_version": BRIDGE_PROTOCOL_VERSION,
            "type": "call",
            "path": "song",
            "name": "sunny_legacy_prepare",
            "args": [request],
        }
    )
    assert not response["success"]
    assert not target.registry._operations
    assert target.live.song.tempo == 120.0


def test_original_writable_value_drift_is_not_recaptured(target):
    """Planning before-state cannot silently refresh at preparation."""
    target.live.song.tempo = 135.0
    journal = call(target, "sunny_legacy_prepare", intent(target))
    assert journal["outcome"] == "declined" and journal["started_calls"] == 0
    assert target.live.song.tempo == 135.0


def test_same_named_track_substitution_and_reorder_decline(target):
    """Equal labels cannot substitute a retained native target."""
    song = target.live.song
    original = song._tracks[0]
    song._tracks[0] = Track(song, original.name, "midi")
    request = intent(
        target, command={"type": "set", "path": "song/tracks/0", "name": "mute", "args": [True]}
    )
    result = call(target, "sunny_legacy_prepare", request)
    assert result["outcome"] == "declined"
    assert original.mute is False and song._tracks[0].mute is False


def test_dense_workflow_requires_previous_acknowledgment(target):
    """A missing predecessor ACK poisons continuation without a fresh workflow."""
    first = intent(target)
    assert call(target, "sunny_legacy_prepare", first)["outcome"] == "prepared"
    second = intent(target, 2)
    assert call(target, "sunny_legacy_prepare", second)["outcome"] == "declined"
    assert call(target, "sunny_legacy_execute", token(first))["outcome"] == "declined"
    assert target.live.song.tempo == 120.0


def test_finish_releases_handles_but_retains_original_declined_journal(target):
    """Closing authority releases all graph references while preserving tokens."""
    request = intent(target)
    assert call(target, "sunny_legacy_prepare", request)["outcome"] == "prepared"
    assert call(target, "sunny_legacy_finish", target.scope)["outcome"] == "closed"
    record = target.registry._operations[request["operation_id"]]
    assert not {"scope", "target", "parameter", "peer", "extra"} & set(record)
    assert target.registry._legacy.used_nodes == 0
    assert call(target, "sunny_legacy_operation", token(request))["outcome"] == "declined"
    assert call(target, "sunny_legacy_execute", token(request))["started_calls"] == 0


@pytest.mark.parametrize(
    "method,args", [("create_midi_track", [0]), ("create_scene", [0]), ("create_return_track", [])]
)
def test_owned_creation_preserves_old_identity_and_continues(target, method, args):
    """Exact structural transitions preserve old objects and advance one revision."""
    old_tracks = tuple(target.live.song.tracks)
    old_slots = tuple(old_tracks[0].clip_slots)
    result = execute(
        target,
        intent(target, command={"type": "call", "path": "song", "name": method, "args": args}),
    )
    assert result["outcome"] == "acknowledged", result
    assert target.revision == 1
    if method == "create_midi_track":
        assert tuple(target.live.song.tracks)[1:] == old_tracks
    elif method == "create_scene":
        assert tuple(old_tracks[0].clip_slots)[1:] == old_slots
    else:
        assert len(old_tracks[0].mixer_device.sends) == 2
    next_request = intent(
        target, 2, {"type": "set", "path": "song/tracks/0", "name": "name", "args": ["Owned"]}
    )
    assert execute(target, next_request)["outcome"] == "acknowledged"


def test_clip_creation_then_notes_clear_and_delete(target):
    """Fresh Score Clip creation remains usable under mandatory authority."""
    slot_path = "song/tracks/0/clip_slots/0"
    assert (
        execute(
            target,
            intent(
                target,
                command={"type": "call", "path": slot_path, "name": "create_clip", "args": [4.0]},
            ),
        )["outcome"]
        == "acknowledged"
    )
    notes = [
        {
            "pitch": 60,
            "start_time": 0.0,
            "duration": 1.0,
            "velocity": 100,
            "mute": False,
            "probability": 1.0,
            "velocity_deviation": 0.0,
            "release_velocity": 64.0,
        }
    ]
    result = execute(
        target,
        intent(
            target,
            2,
            {
                "type": "call",
                "path": slot_path + "/clip",
                "name": "add_new_notes",
                "args": [{"notes": notes}],
            },
        ),
    )
    assert result["outcome"] == "acknowledged", result
    assert (
        execute(
            target,
            intent(
                target,
                3,
                {
                    "type": "call",
                    "path": slot_path + "/clip",
                    "name": "sunny_clear_all_envelopes",
                    "args": [],
                },
            ),
        )["outcome"]
        == "acknowledged"
    )
    assert (
        execute(
            target,
            intent(
                target, 4, {"type": "call", "path": slot_path, "name": "delete_clip", "args": []}
            ),
        )["outcome"]
        == "acknowledged"
    )
    assert target.live.song.tracks[0].clip_slots[0].has_clip is False


def test_stopped_cue_has_four_native_phases_and_original_playhead(target):
    """Stopped cue creation journals each call and restores its original playhead."""
    result = execute(
        target,
        intent(
            target,
            command={
                "type": "call",
                "path": "song",
                "name": "sunny_set_cue",
                "args": [8.0, "Section"],
            },
        ),
    )
    assert result["outcome"] == "acknowledged", result
    assert result["started_calls"] == result["returned_calls"] == 4
    assert target.live.song.current_song_time == 0.0
    assert target.live.song.cue_points[0].name == "Section"
    assert result["diagnostic"]["created"][0]["kind"] == "cue"
    assert call(target, "sunny_legacy_scope", target.scope)["outcome"] == "ready"


def test_scoped_reads_and_pure_doctor_reads_keep_distinct_authority(target):
    """Read values use the original graph; diagnostics do not capture another Set."""
    authority = target.registry._legacy
    count = len(authority.scopes)
    for name in (
        "sunny_get_target_profile",
        "sunny_get_scene_count",
        "sunny_get_track_count",
        "sunny_get_return_track_count",
    ):
        call(target, name)
    assert len(authority.scopes) == count
    observed = call(
        target,
        "sunny_legacy_read",
        {
            **target.scope,
            "graph_revision": 0,
            "command": {"type": "get", "path": "song", "name": "tempo", "args": []},
        },
    )
    assert observed["outcome"] == "observed" and observed["value"] == 120.0
    target.live.song._tracks.reverse()
    declined = call(
        target,
        "sunny_legacy_read",
        {
            **target.scope,
            "graph_revision": 0,
            "command": {"type": "get", "path": "song", "name": "tempo", "args": []},
        },
    )
    assert declined["outcome"] == "declined" and declined["value"] is None


def test_instrument_parameter_and_routing_use_owned_handles(target):
    """An owned instrument transition admits real parameter and routing continuation."""
    path = "song/tracks/0"
    inserted = execute(
        target,
        intent(
            target,
            command={"type": "call", "path": path, "name": "insert_device", "args": ["Drift"]},
        ),
    )
    assert inserted["outcome"] == "acknowledged", inserted
    assert target.revision == 1
    device_path = path + "/devices/0"
    result = execute(
        target,
        intent(
            target,
            2,
            {
                "type": "call",
                "path": device_path,
                "name": "sunny_set_device_parameter",
                "args": ["Device On", 1.0, "value", 0.0, 1.0],
            },
        ),
    )
    assert result["outcome"] == "acknowledged", result
    track = target.live.song.tracks[0]
    routes = target.handler._output_routing_snapshot(track)
    external = next(
        item
        for item in routes["available_output_routing_types"]["available_output_routing_types"]
        if item["display_name"] == "Ext. Out"
    )
    result = execute(
        target,
        intent(
            target,
            3,
            {
                "type": "call",
                "path": path,
                "name": "sunny_set_output_routing_type",
                "args": [external],
            },
        ),
    )
    assert result["outcome"] == "acknowledged", result
    assert result["result"]["graph_revision"] == 1
    assert call(target, "sunny_legacy_scope", target.scope)["outcome"] == "ready"


@pytest.mark.parametrize(
    "failure", ["raises_after_effect", "malformed_readback", "oversized_readback"]
)
def test_started_effect_keeps_bounded_original_partial_without_replay(target, monkeypatch, failure):
    """Independent host failures preserve phase evidence and never repeat a setter."""
    descriptor = type(target.live.song).tempo
    original = descriptor._setter
    entered = []

    def native(song, value):
        entered.append(value)
        original(song, value)
        if failure == "raises_after_effect":
            raise RuntimeError("provider raised after setting tempo")
        inject(song, "tempo", True if failure == "malformed_readback" else "x" * 50000)

    monkeypatch.setattr(descriptor, "_setter", native)
    request = intent(target)
    result = execute(target, request)
    assert result["outcome"] == "partial" and result["native_mutation_started"]
    assert result["started_calls"] == 1
    assert result["returned_calls"] == (0 if failure == "raises_after_effect" else 1)
    assert result["result"] is None and len(result["error"].encode()) <= 2048
    assert call(target, "sunny_legacy_execute", token(request)) == result
    assert call(target, "sunny_legacy_operation", token(request)) == result
    assert entered == [140.0]


def test_reservation_failure_is_before_native_entry(target, monkeypatch):
    """An exhausted shared retained-byte budget refuses before a setter or ID reservation."""
    from Sunny import legacy

    authority = target.registry._legacy
    monkeypatch.setattr(legacy, "MAX_BYTES", authority.used_bytes + 100)
    response = target.handler.handle(
        {
            "bridge_protocol_version": BRIDGE_PROTOCOL_VERSION,
            "type": "call",
            "path": "song",
            "name": "sunny_legacy_prepare",
            "args": [intent(target)],
        }
    )
    assert not response["success"]
    assert not target.registry._operations and target.live.song.tempo == 120.0


def test_shared_family_collision_never_creates_legacy_effect_authority(target):
    """An ordinary/managed operation ID cannot be reinterpreted as a generic intent."""
    request = intent(target)
    target.registry._operations[request["operation_id"]] = {"ordinary": True}
    response = target.handler.handle(
        {
            "bridge_protocol_version": BRIDGE_PROTOCOL_VERSION,
            "type": "call",
            "path": "song",
            "name": "sunny_legacy_prepare",
            "args": [request],
        }
    )
    assert not response["success"]
    assert target.live.song.tempo == 120.0


def test_fresh_peer_may_query_but_never_execute_prepared_original(target):
    """Reconnect is original-token inspection without replacement effect authority."""
    request = intent(target)
    assert call(target, "sunny_legacy_prepare", request)["outcome"] == "prepared"
    left, right = socket.socketpair()
    peer = PeerControl(left)
    peer.phase("native")
    try:
        with peer_scope(peer):
            assert call(target, "sunny_legacy_operation", token(request))["outcome"] == "prepared"
            declined = call(target, "sunny_legacy_execute", token(request))
            assert declined["outcome"] == "declined" and declined["started_calls"] == 0
            assert target.live.song.tempo == 120.0
    finally:
        peer.close()
        left.close()
        right.close()


def test_new_document_reports_original_unknown_epoch_without_rebinding(target):
    """Value-equal Set replacement gives unavailable original evidence, not fresh authority."""
    request = intent(target)
    assert call(target, "sunny_legacy_prepare", request)["outcome"] == "prepared"
    replacement = LiveSet(midi_tracks=2, return_tracks=1)
    target.live.surface._song = replacement.song  # Surface properties return a fresh wrapper.
    target.registry._surface._song = replacement.song
    result = call(target, "sunny_legacy_operation", token(request))
    assert result["outcome"] == "unknown_epoch"
    assert result["bridge_instance"] == request["bridge_instance"]
    assert result["document_token"] == request["document_token"]
    assert result["result"] is None and result["error"] is None
    assert replacement.song.tempo == 120.0


def test_graph_accounting_and_identity_reservation_precede_creation(target, monkeypatch):
    """Exact settled bytes release reservations and refuse exhausted nodes before creation."""
    from Sunny import legacy

    authority = target.registry._legacy
    assert execute(target, intent(target))["outcome"] == "acknowledged"
    graph = authority.scopes[target.scope["scope_id"]]["graph"]
    assert graph.previous is None
    expected = graph.encoded_bytes + sum(
        record["budget"] for record in target.registry._operations.values()
    )
    assert authority.used_bytes == expected and authority.reserved_nodes == 0
    monkeypatch.setattr(legacy, "MAX_NODES", authority.used_nodes + 1)
    request = intent(
        target, 2, {"type": "call", "path": "song", "name": "create_midi_track", "args": [-1]}
    )
    response = target.handler.handle(
        {
            "bridge_protocol_version": BRIDGE_PROTOCOL_VERSION,
            "type": "call",
            "path": "song",
            "name": "sunny_legacy_prepare",
            "args": [request],
        }
    )
    assert not response["success"] and len(target.live.song.tracks) == 2


@pytest.mark.parametrize("method", ["delete_clip", "sunny_clear_all_envelopes"])
def test_existing_opaque_envelopes_decline_without_destructive_entry(target, method):
    """Presence or sampled values never establish complete existing envelope content."""
    slot_path = "song/tracks/0/clip_slots/0"
    assert (
        execute(
            target,
            intent(
                target,
                command={"type": "call", "path": slot_path, "name": "create_clip", "args": [4.0]},
            ),
        )["outcome"]
        == "acknowledged"
    )
    clip = target.live.song.tracks[0].clip_slots[0].clip
    clip._envelopes.add("unobserved native content")
    # Capture a deliberately new original scope that observes presence, yet
    # cannot turn it into complete destructive content authority.
    captured = call(target, "sunny_legacy_scope", {**target.scope, "scope_id": None})
    assert captured["outcome"] == "ready"
    target.scope["scope_id"], target.revision = captured["scope_id"], 0
    command = {
        "type": "call",
        "path": slot_path if method == "delete_clip" else slot_path + "/clip",
        "name": method,
        "args": [],
    }
    request = intent(target, command=command)
    request["operation_id"] = "9" * 32
    result = call(target, "sunny_legacy_prepare", request)
    assert result["outcome"] == "declined" and result["started_calls"] == 0
    assert clip.has_envelopes is True and target.live.song.tracks[0].clip_slots[0].clip is clip


def test_protocol47_raw_setter_gate_does_not_resolve_or_mutate(target, monkeypatch):
    """Pin the synchronized admission transition without weakening production WIP46."""
    from Sunny import handler

    monkeypatch.setattr(handler, "BRIDGE_PROTOCOL_VERSION", 47)
    entered = []
    monkeypatch.setattr(target.handler, "_resolve_path", lambda path: entered.append(path))
    response = target.handler.handle(
        {
            "bridge_protocol_version": 47,
            "type": "set",
            "path": "song",
            "name": "tempo",
            "args": [140.0],
        }
    )
    assert response == {
        "success": False,
        "error": "Raw native mutation requires prepared scope authority",
    }
    assert entered == [] and target.live.song.tempo == 120.0


def test_unrelated_audio_clip_identity_does_not_invoke_midi_population_api(target, monkeypatch):
    """Mixed Set capture retains Audio Clip identity without inventing audio-content authority."""
    slot = target.live.song.tracks[0].clip_slots[0]
    slot.create_clip(4.0)
    clip = slot.clip
    inject(clip, "is_midi_clip", False)
    inject(clip, "is_audio_clip", True)
    monkeypatch.setattr(
        clip, "get_all_notes_extended", lambda: pytest.fail("MIDI API read on Audio Clip")
    )
    captured = call(target, "sunny_legacy_scope", {**target.scope, "scope_id": None})
    assert captured["outcome"] == "ready", captured
    target.scope["scope_id"] = captured["scope_id"]
    assert execute(target, intent(target))["outcome"] == "acknowledged"
    deletion = call(
        target,
        "sunny_legacy_prepare",
        intent(
            target,
            2,
            {
                "type": "call",
                "path": "song/tracks/0/clip_slots/0",
                "name": "delete_clip",
                "args": [],
            },
        ),
    )
    assert deletion["outcome"] == "declined" and deletion["started_calls"] == 0
    assert slot.clip is clip


def test_note_change_event_cannot_be_erased_by_equal_restored_values(target):
    """An event indicating intervening edits invalidates original authority even after reversion."""
    slot_path = "song/tracks/0/clip_slots/0"
    assert (
        execute(
            target,
            intent(
                target,
                command={"type": "call", "path": slot_path, "name": "create_clip", "args": [4.0]},
            ),
        )["outcome"]
        == "acknowledged"
    )
    clip = target.live.song.tracks[0].clip_slots[0].clip
    assert tuple(clip.get_all_notes_extended()) == ()

    clip._notify_notes_changed()
    result = call(
        target,
        "sunny_legacy_prepare",
        intent(
            target,
            2,
            {
                "type": "call",
                "path": slot_path + "/clip",
                "name": "sunny_clear_all_envelopes",
                "args": [],
            },
        ),
    )
    assert result["outcome"] == "declined" and result["started_calls"] == 0
    assert tuple(clip.get_all_notes_extended()) == ()


def test_disconnect_during_final_before_getter_declines_before_setter(target, monkeypatch):
    """A returned getter cannot authorize setter entry after that peer has left."""
    request = intent(target)
    assert call(target, "sunny_legacy_prepare", request)["outcome"] == "prepared"
    graph = target.registry._legacy.scopes[target.scope["scope_id"]]["graph"]
    original = graph.check_before
    calls = []

    def disconnect_after_observation(node, fields=None):
        original(node, fields)
        if node["kind"] == "song":
            calls.append(node)
            if len(calls) == 2:  # execute admission, then the final phase before-state
                target.remote.close()

    monkeypatch.setattr(graph, "check_before", disconnect_after_observation)
    result = call(target, "sunny_legacy_execute", token(request))
    assert result["outcome"] == "declined"
    assert result["native_mutation_started"] is False
    assert result["started_calls"] == result["returned_calls"] == 0
    assert target.live.song.tempo == 120.0


@pytest.mark.parametrize(
    "parameter,field,first,second",
    [
        ("volume", "display_value", -6.0, -3.0),
        ("panning", "value", 0.25, 0.75),
        ("track_activator", "value", 0.0, 1.0),
        ("sends/0", "display_value", -12.0, -6.0),
    ],
)
def test_owned_parameter_coupled_readback_permits_second_original_write(
    target, parameter, field, first, second
):
    """Actual model writes couple value/display; only the original target is refreshed."""
    path = "song/tracks/0/mixer_device/" + parameter
    for ordinal, value in enumerate((first, second), 1):
        result = execute(
            target,
            intent(target, ordinal, {"type": "set", "path": path, "name": field, "args": [value]}),
        )
        assert result["outcome"] == "acknowledged", result
    unrelated = target.live.song.tracks[1].mixer_device.volume
    unrelated.display_value = -5.0
    result = call(
        target,
        "sunny_legacy_prepare",
        intent(
            target,
            3,
            {
                "type": "set",
                "path": "song/tracks/1/mixer_device/volume",
                "name": "display_value",
                "args": [-3.0],
            },
        ),
    )
    assert result["outcome"] == "declined" and result["started_calls"] == 0


@pytest.mark.parametrize("capacity", ["nodes", "bytes", "one_node", "field_bytes"])
def test_combined_capture_capacity_stops_before_unreserved_target_getters(
    target, monkeypatch, capacity
):
    """A second scope cannot allocate first and discover the shared bound afterwards."""
    from Sunny import legacy

    authority = target.registry._legacy
    # A scope that an operation has used is not released to make room.
    authority.scopes[target.scope["scope_id"]]["workflow"] = "a" * 32
    observed = []
    descriptor = type(target.live.song).tempo if capacity != "one_node" else Track.name
    original = descriptor._getter
    monkeypatch.setattr(descriptor, "_getter", lambda obj: observed.append(obj) or original(obj))
    if capacity in {"bytes", "field_bytes"}:
        room = (
            1
            if capacity == "bytes"
            else len(legacy._bytes({"binding": "0" * 32, "path": "song", "kind": "song"}))
        )
        monkeypatch.setattr(legacy, "MAX_BYTES", authority.used_bytes + room)
    else:
        monkeypatch.setattr(
            legacy, "MAX_NODES", authority.used_nodes + (1 if capacity == "one_node" else 0)
        )
    used = (authority.used_nodes, authority.used_bytes, len(authority.scopes))
    result = call(target, "sunny_legacy_scope", {**target.scope, "scope_id": None})
    assert result["outcome"] == "declined"
    assert observed == []
    assert (authority.used_nodes, authority.used_bytes, len(authority.scopes)) == used


@pytest.mark.parametrize("limit", ["nodes", "bytes"])
def test_the_room_that_is_reported_is_there_for_an_operation(target, monkeypatch, limit):
    """Plans that were not applied give way to the operation that needs their room."""
    authority = target.registry._legacy
    fresh = {**target.scope, "scope_id": None}
    others = [call(target, "sunny_legacy_scope", fresh)["scope_id"] for _ in range(3)]
    command = {"type": "call", "path": "song", "name": "create_midi_track", "args": [0]}
    request = intent(target, command=command)
    graph = authority.scopes[target.scope["scope_id"]]["graph"]
    if limit == "nodes":
        need = authority._node_budget(command, graph)
        monkeypatch.setattr(legacy, "MAX_NODES", authority.used_nodes + need - 1)
    else:
        need = authority._graph_budget(command, graph) + 8192 + 16384
        need += len(legacy._bytes(request))
        monkeypatch.setattr(legacy, "MAX_BYTES", authority.used_bytes + need - 1)
    left = call(target, "sunny_legacy_scope", target.scope)[f"{limit}_left"]
    used = graph.identity_count if limit == "nodes" else graph.encoded_bytes
    assert left == getattr(legacy, f"MAX_{limit.upper()}") - used
    assert left >= need
    assert call(target, "sunny_legacy_prepare", request)["outcome"] == "prepared"
    assert target.scope["scope_id"] in authority.scopes
    assert len([scope for scope in others if scope in authority.scopes]) < 3


@pytest.mark.parametrize("limit", ["scopes", "nodes", "bytes"])
def test_plans_that_are_never_applied_do_not_block_new_ones(target, monkeypatch, limit):
    """The oldest scopes that no operation has used make room for the next."""
    from Sunny import legacy

    authority = target.registry._legacy
    used = authority.scopes[target.scope["scope_id"]]
    used["workflow"] = "a" * 32
    if limit == "scopes":
        monkeypatch.setattr(legacy, "MAX_SCOPES", 4)
    elif limit == "nodes":
        monkeypatch.setattr(legacy, "MAX_NODES", 4 * authority.used_nodes)
    else:
        monkeypatch.setattr(legacy, "MAX_BYTES", 4 * authority.used_bytes + 64)
    fresh = {**target.scope, "scope_id": None}
    captured = [call(target, "sunny_legacy_scope", fresh) for _ in range(12)]
    assert {reply["outcome"] for reply in captured} == {"ready"}
    assert len(authority.scopes) <= 4
    assert authority.scopes[used["id"]] is used
    assert authority.used_nodes == sum(
        scope["graph"].identity_count for scope in authority.scopes.values()
    )
    first, last = ({**target.scope, "scope_id": captured[index]["scope_id"]} for index in (0, -1))
    assert call(target, "sunny_legacy_scope", first)["outcome"] == "unknown_scope"
    assert call(target, "sunny_legacy_scope", last)["outcome"] == "ready"


def test_structural_candidate_shares_original_baselines_and_uses_reserved_delta(target):
    """Verified creation does not duplicate the already charged before-state graph."""
    authority = target.registry._legacy
    graph = authority.scopes[target.scope["scope_id"]]["graph"]
    node = graph.node("song/tracks/0/mixer_device/volume")
    result = execute(
        target,
        intent(
            target, command={"type": "call", "path": "song", "name": "create_scene", "args": [-1]}
        ),
    )
    assert result["outcome"] == "acknowledged", result
    candidate = authority.scopes[target.scope["scope_id"]]["graph"]
    assert candidate.node("song/tracks/0/mixer_device/volume") is node
    assert candidate.previous is None
    assert authority.used_nodes == candidate.identity_count
    assert authority.used_bytes == candidate.encoded_size() + sum(
        record["budget"] for record in target.registry._operations.values() if record.get("legacy")
    )


def test_candidate_observation_does_not_erase_original_note_change_event(target, monkeypatch):
    """The old listener stays authoritative until the replacement graph is committed."""
    slot_path = "song/tracks/0/clip_slots/0"
    assert (
        execute(
            target,
            intent(
                target,
                command={"type": "call", "path": slot_path, "name": "create_clip", "args": [4.0]},
            ),
        )["outcome"]
        == "acknowledged"
    )
    clip = target.live.song.tracks[0].clip_slots[0].clip
    original = clip.get_all_notes_extended

    def observation_with_event():
        result = original()
        clip._notify_notes_changed()
        return result

    monkeypatch.setattr(clip, "get_all_notes_extended", observation_with_event)
    result = execute(
        target,
        intent(target, 2, {"type": "call", "path": "song", "name": "create_scene", "args": [-1]}),
    )
    assert result["outcome"] == "partial", result
    assert result["started_calls"] == result["returned_calls"] == 1
    assert clip is target.live.song.tracks[0].clip_slots[0].clip


def test_unexpected_device_population_stops_before_unreserved_parameter_getters(
    target, monkeypatch
):
    """An oversized actual creation keeps Partial evidence without capturing more authority."""
    original = Track.insert_device
    native = []
    parameter_reads = []

    def insert(track, *args):
        original(track, *args)
        native.append(track)
        device = next(member for member in track.devices if member is not track.mixer_device)
        parameters = tuple(DeviceParameter(f"new {index}") for index in range(2000))
        inject(device, "parameters", parameters)

    monkeypatch.setattr(Track, "insert_device", insert)
    monkeypatch.setattr(
        DeviceParameter.name,
        "_getter",
        lambda parameter: parameter_reads.append(parameter) or parameter._name,
    )
    result = execute(
        target,
        intent(
            target,
            command={
                "type": "call",
                "path": "song/tracks/0",
                "name": "insert_device",
                "args": ["Drift"],
            },
        ),
    )
    assert result["outcome"] == "partial", result
    assert result["started_calls"] == result["returned_calls"] == 1
    assert len(native) == 1 and parameter_reads == []


def test_device_parameter_getter_drift_declines_immediately_before_setter(target, monkeypatch):
    """Helper readback cannot replace the retained parameter's original before-state."""
    assert (
        execute(
            target,
            intent(
                target,
                command={
                    "type": "call",
                    "path": "song/tracks/0",
                    "name": "insert_device",
                    "args": ["Drift"],
                },
            ),
        )["outcome"]
        == "acknowledged"
    )
    track = target.live.song.tracks[0]
    device = next(member for member in track.devices if member is not track.mixer_device)
    parameter = next(
        parameter for parameter in device.parameters if parameter.name == "Filter Freq"
    )
    wanted = intent(
        target,
        2,
        {
            "type": "call",
            "path": "song/tracks/0/devices/0",
            "name": "sunny_set_device_parameter",
            "args": ["Filter Freq", 0.2, "value", 0.0, 1.0],
        },
    )
    assert call(target, "sunny_legacy_prepare", wanted)["outcome"] == "prepared"
    descriptor = DeviceParameter.default_value
    original = descriptor._getter
    setters = []
    original_write = DeviceParameter.value._setter

    def drift_from_helper(obj):
        if obj is parameter:
            obj._value = 0.8
        return original(obj)

    monkeypatch.setattr(descriptor, "_getter", drift_from_helper)
    monkeypatch.setattr(
        DeviceParameter.value,
        "_setter",
        lambda obj, value: setters.append((obj, value)) or original_write(obj, value),
    )
    result = call(target, "sunny_legacy_execute", token(wanted))
    assert result["outcome"] == "declined", result
    assert result["started_calls"] == result["returned_calls"] == 0
    assert setters == [] and parameter.value == 0.8


def _fresh_scope(target):
    call(target, "sunny_legacy_finish", target.scope)
    captured = call(target, "sunny_legacy_scope", {**target.scope, "scope_id": None})
    assert captured["outcome"] == "ready", captured
    target.scope["scope_id"], target.revision = captured["scope_id"], 0


def test_a_set_with_a_group_is_captured_and_its_tracks_stay_writable(target):
    """Live refuses to read a Group's arm state, which is then no writable baseline."""
    song = target.live.song
    # Its audio member is offered the Group as an output, whose name follows the Group's.
    group = song.group_tracks(song.tracks[1], song.create_audio_track(2))
    position = song.tracks.index(group)
    _fresh_scope(target)

    def set_track(number, index, name, value):
        command = {"type": "set", "path": f"song/tracks/{index}", "name": name, "args": [value]}
        return execute(target, intent(target, number, command))

    assert set_track(1, position + 1, "arm", False)["outcome"] == "acknowledged"
    assert set_track(2, position, "name", "Strings")["outcome"] == "acknowledged"
    assert group.name == "Strings"
    command = {"type": "set", "path": f"song/tracks/{position}", "name": "arm", "args": [False]}
    refused = call(target, "sunny_legacy_prepare", intent(target, 3, command))
    assert refused["outcome"] == "declined" and "unavailable" in refused["error"], refused


@pytest.mark.parametrize("nested", [False, True])
def test_an_instrument_on_a_grouped_track_selects_its_group(target, nested):
    """Live 12.4.5 sends it to the immediate parent Group, not to Main."""
    song = target.live.song
    track = song.tracks[0]
    group = song.group_tracks(track)
    if nested:
        song.group_tracks(group)
    _fresh_scope(target)
    path = f"song/tracks/{song.tracks.index(track)}"
    command = {"type": "call", "path": path, "name": "insert_device", "args": ["Drift"]}
    result = execute(target, intent(target, command=command))
    assert result["outcome"] == "acknowledged", result
    assert (track.output_routing_type.display_name, track.group_track) == (group.name, group)


@pytest.mark.parametrize("grouped", [False, True])
def test_an_instrument_that_selects_another_output_is_reported(target, monkeypatch, grouped):
    """Main is wrong for a grouped Track, and any other Track is wrong for every Track."""
    song = target.live.song
    track = song.tracks[0]
    if grouped:
        song.group_tracks(track)
    _fresh_scope(target)
    original = Track.insert_device

    def insert(self, *args):
        device = original(self, *args)
        kind = "Main" if grouped else "Return"
        self.output_routing_type = next(
            item
            for item in self.available_output_routing_types
            if (item.category == 3 if kind == "Main" else item.category == 4)
        )
        return device

    monkeypatch.setattr(Track, "insert_device", insert)
    path = f"song/tracks/{song.tracks.index(track)}"
    command = {"type": "call", "path": path, "name": "insert_device", "args": ["Drift"]}
    result = execute(target, intent(target, command=command))
    assert result["outcome"] == "partial", result
    assert "did not select the Track's Group or the retained master" in result["error"]


def test_parameter_without_a_native_display_value_is_captured_and_written(target, monkeypatch):
    """Live 12.4.5 refuses the display value of, for example, Delay's "LFO Synced"."""
    track = target.live.song.tracks[0]
    track.insert_device("Delay")
    device = next(member for member in track.devices if member is not track.mixer_device)
    parameter = next(member for member in device.parameters if member.name == "Feedback")
    descriptor = DeviceParameter.display_value
    original = descriptor._getter

    def refuse(obj):
        if obj is parameter:
            raise RuntimeError("Invalid display value")
        return original(obj)

    monkeypatch.setattr(descriptor, "_getter", refuse)
    _fresh_scope(target)

    def write(number, field, value):
        return intent(
            target,
            number,
            {
                "type": "call",
                "path": "song/tracks/0/devices/0",
                "name": "sunny_set_device_parameter",
                "args": ["Feedback", value, field, 0.0, 1.0],
            },
        )

    for number, value in enumerate((0.25, 0.75), 1):
        result = execute(target, write(number, "value", value))
        assert result["outcome"] == "acknowledged", result
        assert parameter.value == value
    refused = write(3, "display_value", 0.5)
    result = call(target, "sunny_legacy_prepare", refused)
    if result["outcome"] == "prepared":
        result = call(target, "sunny_legacy_execute", token(refused))
    assert result["outcome"] == "declined", result
    assert result["native_mutation_started"] is False and result["started_calls"] == 0
    assert parameter.value == 0.75


@pytest.mark.parametrize("member", ["value", "name"])
def test_other_refused_parameter_getters_still_decline_the_capture(target, monkeypatch, member):
    """Only the optional display value may be unavailable."""

    def refuse(_obj):
        raise RuntimeError("Native getter failed")

    monkeypatch.setattr(getattr(DeviceParameter, member), "_getter", refuse)
    call(target, "sunny_legacy_finish", target.scope)
    captured = call(target, "sunny_legacy_scope", {**target.scope, "scope_id": None})
    assert captured["outcome"] == "declined"
    assert captured["error"] == "Native getter failed"


def _cue(target, beat=12.0):
    """Describe the creation or rename of one cue."""
    command = {"type": "call", "path": "song", "name": "sunny_set_cue", "args": [beat, "Section"]}
    return intent(target, command=command)


def _cue_calls(monkeypatch, song, after=lambda calls: None, toggle=None):
    """Record every native cue call in order, with ``after`` run once each has taken effect."""
    calls = []
    move, rename = type(song).current_song_time._setter, CuePoint.name._setter
    toggle = toggle or type(song).set_or_delete_cue

    def wrap(callback, entry):
        def call(*args):
            calls.append(entry or args[1])
            callback(*args)
            after(calls)

        return call

    monkeypatch.setattr(type(song).current_song_time, "_setter", wrap(move, None))
    monkeypatch.setattr(type(song), "set_or_delete_cue", wrap(toggle, "toggle"))
    monkeypatch.setattr(CuePoint.name, "_setter", wrap(rename, None))
    return calls


def _play(song, running=True):
    """Start transport at a constant position, with Global Quantization at None."""
    song.set_transport_flag("is_playing", running)
    if running:
        song.clip_trigger_quantization = 0


@pytest.mark.parametrize(("running", "beat"), [(False, 12.0), (True, 12.0), (True, 41.5)])
def test_new_cue_is_toggled_only_after_the_playhead_arrived(target, monkeypatch, running, beat):
    """Live applies a playhead move two turns later; an early toggle hits the old position."""
    song = target.live.song
    song.set_or_delete_cue()  # An early toggle would delete this cue at the old position.
    original = song.cue_points[0]
    _play(song, running)
    _fresh_scope(target)
    calls = _cue_calls(monkeypatch, song)
    result = execute(target, _cue(target, beat))
    assert result["outcome"] == "acknowledged", result
    assert result["started_calls"] == result["returned_calls"] == 4
    assert result["result"]["value"] == {
        "action": "created",
        "requested_time": beat,
        "observed_time": beat,
        "requested_name": "Section",
        "observed_name": "Section",
    }
    assert calls == [beat, "toggle", "Section", 0.0]
    assert song.current_song_time == 0.0 and song.is_playing is running
    assert [cue.time for cue in song.cue_points] == [0.0, beat]
    assert song.cue_points[0] is original
    tempo = execute(target, intent(target, 2))
    assert tempo["outcome"] == "acknowledged", tempo


@pytest.mark.parametrize(
    ("numerator", "beat", "exact"), [(4, 41.5, False), (3, 8.0, False), (3, 9.0, True)]
)
def test_stopped_cue_off_a_bar_line_is_refused_before_any_change(
    target, monkeypatch, numerator, beat, exact
):
    """While stopped, Live rounds a new cue to a bar line."""
    song = target.live.song
    song.signature_numerator = numerator
    _fresh_scope(target)
    calls = _cue_calls(monkeypatch, song)
    result = execute(target, _cue(target, beat))
    if exact:
        assert result["outcome"] == "acknowledged", result
        assert song.cue_points[0].time == beat
        return
    assert result["outcome"] == "declined" and "bar line" in result["error"], result
    assert result["native_mutation_started"] is False and result["started_calls"] == 0
    assert calls == [] and song.cue_points == ()


@pytest.mark.parametrize(
    ("quantization", "speed", "reason"),
    [(4, 0.0, "Global Quantization"), (0, 0.5, "playhead moves on")],
)
def test_playing_cue_that_cannot_be_exact_is_refused_before_any_change(
    target, monkeypatch, quantization, speed, reason
):
    """Launch quantization and an advancing position both make the toggle inexact."""
    song = target.live.song
    _play(song)
    song.clip_trigger_quantization, song.beats_per_turn = quantization, speed
    _fresh_scope(target)
    calls = _cue_calls(monkeypatch, song)
    result = execute(target, _cue(target))
    assert result["outcome"] == "declined" and reason in result["error"], result
    assert result["started_calls"] == 0 and calls == [] and song.cue_points == ()


def test_cue_moved_by_a_wide_grid_reports_the_cue_it_deleted(target, monkeypatch):
    """The grid is not readable, so its effect is reported from the whole cue list."""
    song = target.live.song
    song.place_cue(16.0, "Verse")
    song.cue_snap_bars = 4
    _fresh_scope(target)
    calls = _cue_calls(monkeypatch, song)
    result = execute(target, _cue(target, 20.0))
    assert result["outcome"] == "partial", result
    assert "Deleted cues: 'Verse' at beat 16" in result["error"]
    assert calls == [20.0, "toggle"] and song.cue_points == ()


@pytest.mark.parametrize("effect", ["no move", "no toggle", "peer left"])
def test_cue_that_changed_nothing_ends_declined_with_its_playhead_restored(
    target, monkeypatch, effect
):
    """A verified return to the original state leaves no partial result behind."""
    song = target.live.song
    song.place_playhead(7.0)
    _fresh_scope(target)

    def after(calls):
        if effect == "no move" and len(calls) == 1:
            song.place_playhead(7.0)
        if effect == "peer left" and len(calls) == 1:
            target.remote.close()

    toggle = (lambda obj: None) if effect == "no toggle" else None
    calls = _cue_calls(monkeypatch, song, after, toggle)
    request = _cue(target)
    result = execute(target, request)
    assert result["outcome"] == "declined" and result["error"], result
    assert result["native_mutation_started"] is True and result["result"] is None
    assert result["diagnostic"]["created"] == []
    expected = [12.0, "toggle", 7.0] if effect == "no toggle" else [12.0, 7.0]
    assert calls == expected
    assert result["started_calls"] == result["returned_calls"] == len(expected)
    assert song.current_song_time == 7.0 and song.cue_points == ()
    assert call(target, "sunny_legacy_execute", token(request)) == result
    assert calls == expected


@pytest.mark.parametrize("boundary", [1, 2, 3, 4])
@pytest.mark.parametrize("running", [False, True])
@pytest.mark.parametrize(
    "drift", ["is_playing", "session_record", "record_mode", "playhead", "peer", "name", "time"]
)
def test_cue_drift_between_phases_stops_later_phases(target, monkeypatch, boundary, drift, running):
    """Another change during the operation is never overwritten or compensated."""
    song = target.live.song
    original = song.place_cue(0.0, "Original")
    _play(song, running)
    song.place_playhead(8.0)
    _fresh_scope(target)

    def after(calls):
        if len(calls) != boundary:
            return
        if drift == "peer":
            target.remote.close()
        elif drift == "playhead":
            song.place_playhead(20.0)
        elif drift == "name":
            original._name = "External edit"
        elif drift == "time":
            original._time = 2.0
        else:
            song.set_transport_flag(drift, not running if drift == "is_playing" else True)

    calls = _cue_calls(monkeypatch, song, after)
    result = execute(target, _cue(target))
    if (drift, boundary) == ("peer", 1):
        assert result["outcome"] == "declined" and calls == [12.0, 8.0], result
        return
    if (drift, boundary) in {("peer", 4), ("playhead", 2), ("playhead", 3)}:
        # The cue is right and its last effect can be observed without the peer.
        assert result["outcome"] == "acknowledged", result
        return
    assert result["outcome"] == "partial", result
    assert calls == [12.0, "toggle", "Section", 8.0][:boundary]
    assert result["started_calls"] == result["returned_calls"] == boundary


def test_wrong_time_created_cue_is_not_restored_or_renamed(target, monkeypatch):
    """A novel handle alone is insufficient: its time must match before restoration."""
    song = target.live.song
    toggle = type(song).set_or_delete_cue

    def create_elsewhere(obj):
        toggle(obj)
        obj._cue_points[-1]._time += 1.0

    calls = _cue_calls(monkeypatch, song, toggle=create_elsewhere)
    result = execute(target, _cue(target))
    assert result["outcome"] == "partial" and "New cues: beat 13" in result["error"], result
    assert result["started_calls"] == result["returned_calls"] == 2
    assert calls == [12.0, "toggle"] and song.current_song_time == 12.0
    assert song.cue_points[0].time == 13.0 and song.cue_points[0].name != "Section"


@pytest.mark.parametrize("field", ["name", "time"])
def test_existing_cue_before_state_drift_is_rechecked_before_rename(target, monkeypatch, field):
    """A native getter changing the retained cue cannot authorize a fresh name write."""
    song = target.live.song
    song.set_or_delete_cue()
    cue = song.cue_points[0]
    _fresh_scope(target)
    request = intent(
        target,
        command={"type": "call", "path": "song", "name": "sunny_set_cue", "args": [0.0, "Section"]},
    )
    assert call(target, "sunny_legacy_prepare", request)["outcome"] == "prepared"
    descriptor = CuePoint.name
    original = descriptor._getter
    altered = []

    def edit_after_read(obj):
        actual = original(obj)
        if obj is cue and not altered:
            altered.append(obj)
            if field == "name":
                obj._name = "External edit"
            else:
                obj._time = 2.0
        return actual

    monkeypatch.setattr(descriptor, "_getter", edit_after_read)
    setters = []
    monkeypatch.setattr(descriptor, "_setter", lambda obj, value: setters.append(value))
    result = call(target, "sunny_legacy_execute", token(request))
    assert result["outcome"] == "declined", result
    assert result["started_calls"] == result["returned_calls"] == 0
    assert altered == [cue] and setters == []


@pytest.mark.parametrize("boundary", [1, 2, 3, 4])
def test_cue_setter_exception_keeps_started_count_and_never_compensates(
    target, monkeypatch, boundary
):
    """An effect may occur before a call raises; nothing is undone after that."""

    def after(calls):
        if len(calls) == boundary:
            raise RuntimeError("Native raised after effect")

    calls = _cue_calls(monkeypatch, target.live.song, after)
    request = _cue(target)
    result = execute(target, request)
    assert result["outcome"] == "partial", result
    assert result["started_calls"] == boundary and result["returned_calls"] == boundary - 1
    assert len(calls) == boundary
    assert call(target, "sunny_legacy_execute", token(request)) == result
    assert call(target, "sunny_legacy_operation", token(request)) == result
    assert len(calls) == boundary


@pytest.mark.parametrize("other_drift", [False, True])
def test_existing_cue_rename_excludes_only_its_owned_target_from_after_guard(
    target, monkeypatch, other_drift
):
    """The intended one-phase rename remains valid while another old cue stays protected."""
    song = target.live.song
    song.set_or_delete_cue()
    target_cue = song.cue_points[0]
    song.place_playhead(4.0)
    song.set_or_delete_cue()
    other = next(cue for cue in song.cue_points if cue is not target_cue)
    _fresh_scope(target)
    rename = CuePoint.name._setter

    def write(obj, value):
        rename(obj, value)
        if obj is target_cue and other_drift:
            other._name = "External edit"

    monkeypatch.setattr(CuePoint.name, "_setter", write)
    result = execute(
        target,
        intent(
            target,
            command={
                "type": "call",
                "path": "song",
                "name": "sunny_set_cue",
                "args": [0.0, "Section"],
            },
        ),
    )
    assert result["outcome"] == ("partial" if other_drift else "acknowledged"), result
    assert result["started_calls"] == result["returned_calls"] == 1
    assert target_cue.name == "Section" and song.current_song_time == 4.0


def _note(pitch=60, start=0.0, duration=1.0):
    """Supply exact independent note literals, including a duration crossing the range end."""
    return {
        "pitch": pitch,
        "start_time": start,
        "duration": duration,
        "velocity": 100,
        "mute": False,
        "probability": 1.0,
        "velocity_deviation": 0.0,
        "release_velocity": 64.0,
    }


def _original_clip(target):
    """Seed original native content before a deliberately new planning scope."""
    slot = target.live.song.tracks[0].clip_slots[0]
    slot.create_clip(4.0)
    clip = slot.clip
    clip.add_new_notes(
        tuple(
            target.live.module.Clip.MidiNoteSpecification(**note)
            for note in (_note(0), _note(127, 3.75), _note(62, 4.0), _note(64, 8.0))
        )
    )
    target.live.song.advance_turn()
    return clip


@pytest.mark.parametrize("target", [(11, 0, 0), (11, 1, 0)], indirect=True)
def test_versioned_scope_retains_original_clip_and_explicit_note_boundary(target, monkeypatch):
    """An exposed 11.0 stub cannot authorize full notes; unknown notes do not block graph work."""
    clip = _original_clip(target)
    original_getattribute, all_notes = Clip.__getattribute__, Clip.get_all_notes_extended
    full_calls = []

    def exposed(obj, name):
        if name == "get_all_notes_extended":
            return object.__getattribute__(obj, name)
        return original_getattribute(obj, name)

    def versioned_full(obj):
        full_calls.append(obj)
        if obj._live_version < (11, 1):
            raise RuntimeError("get_all_notes_extended requires Live 11.1")
        return all_notes(obj)

    monkeypatch.setattr(Clip, "__getattribute__", exposed)
    monkeypatch.setattr(Clip, "get_all_notes_extended", versioned_full)
    assert callable(clip.get_all_notes_extended)
    _fresh_scope(target)
    graph = target.registry._legacy.scopes[target.scope["scope_id"]]["graph"]
    path = "song/tracks/0/clip_slots/0/clip"
    original_node = graph.node(path)
    legacy = target.live.application.version_tuple() < (11, 1)
    assert original_node["object"] is clip
    assert original_node["note_boundary"] == {
        "entire_population": not legacy,
        "time_span": 4.0 if legacy else None,
        "owned_creation": False,
    }
    assert [note["note_id"] for note in original_node["before"]["notes"]] == (
        [1, 2] if legacy else [1, 2, 3, 4]
    )
    assert graph.encoded_bytes == graph.encoded_size()
    assert execute(target, intent(target))["outcome"] == "acknowledged"
    created = execute(
        target,
        intent(
            target,
            2,
            {"type": "call", "path": "song", "name": "create_midi_track", "args": [0]},
        ),
    )
    assert created["outcome"] == "acknowledged", created
    candidate = target.registry._legacy.scopes[target.scope["scope_id"]]["graph"]
    assert candidate.node("song/tracks/1/clip_slots/0/clip") is original_node
    assert tuple(note.note_id for note in clip.get_notes_by_id((1, 2, 3, 4))) == (1, 2, 3, 4)
    if legacy:
        assert full_calls == []
    else:
        assert full_calls


@pytest.mark.parametrize("target", [(11, 0, 0)], indirect=True)
def test_live11_owned_clip_finite_insertions_and_empty_envelope_clear_continue(target):
    """Fresh authoring proves IDs and its range while leaving whole-population evidence false."""
    original = _original_clip(target)
    _fresh_scope(target)
    slot_path = "song/tracks/1/clip_slots/0"
    create = intent(
        target,
        command={"type": "call", "path": slot_path, "name": "create_clip", "args": [4.0]},
    )
    assert execute(target, create)["outcome"] == "acknowledged"
    clear = intent(
        target,
        2,
        {
            "type": "call",
            "path": slot_path + "/clip",
            "name": "sunny_clear_all_envelopes",
            "args": [],
        },
    )
    assert execute(target, clear)["outcome"] == "acknowledged"
    clip = target.live.song.tracks[1].clip_slots[0].clip
    for ordinal, note in ((3, _note(0)), (4, _note(127, 3.75))):
        request = intent(
            target,
            ordinal,
            {
                "type": "call",
                "path": slot_path + "/clip",
                "name": "add_new_notes",
                "args": [{"notes": [note]}],
            },
        )
        result = execute(target, request)
        assert result["outcome"] == "acknowledged", result
        assert result["started_calls"] == result["returned_calls"] == 1
        assert result["result"]["value"] == [ordinal - 2]
        assert call(target, "sunny_legacy_operation", token(request)) == result
        assert call(target, "sunny_legacy_execute", token(request)) == result
    assert tuple(note.note_id for note in clip.get_notes_by_id((1, 2))) == (1, 2)
    assert tuple(note.note_id for note in original.get_notes_by_id((1, 2, 3, 4))) == (1, 2, 3, 4)
    graph = target.registry._legacy.scopes[target.scope["scope_id"]]["graph"]
    node = graph.node(slot_path + "/clip")
    assert node["note_boundary"] == {
        "entire_population": False,
        "time_span": 4.0,
        "owned_creation": True,
    }
    assert [note["note_id"] for note in node["before"]["notes"]] == [1, 2]
    assert graph.encoded_bytes == graph.encoded_size()


@pytest.mark.parametrize("target", [(11, 0, 0)], indirect=True)
@pytest.mark.parametrize("method", ["delete_clip", "sunny_clear_all_envelopes"])
def test_live11_original_empty_range_does_not_authorize_destructive_content(target, method):
    """An empty range cannot erase an original Clip containing only invisible notes."""
    slot_path = "song/tracks/0/clip_slots/0"
    slot = target.live.song.tracks[0].clip_slots[0]
    slot.create_clip(4.0)
    clip = slot.clip
    clip.add_new_notes((target.live.module.Clip.MidiNoteSpecification(**_note(64, 8.0)),))
    _fresh_scope(target)
    graph = target.registry._legacy.scopes[target.scope["scope_id"]]["graph"]
    assert graph.node(slot_path + "/clip")["before"]["notes"] == []
    request = intent(
        target,
        command={
            "type": "call",
            "path": slot_path if method == "delete_clip" else slot_path + "/clip",
            "name": method,
            "args": [],
        },
    )
    declined = call(target, "sunny_legacy_prepare", request)
    assert declined["outcome"] == "declined"
    assert declined["started_calls"] == declined["returned_calls"] == 0
    assert "Entire original Clip note population is unavailable" in declined["error"]
    assert slot.clip is clip and clip.get_notes_by_id((1,))[0].start_time == 8.0


@pytest.mark.parametrize("target", [(11, 0, 0)], indirect=True)
@pytest.mark.parametrize("at_capture", [False, True])
def test_live11_outside_range_listener_event_is_sticky_before_any_effect(
    target, monkeypatch, at_capture
):
    """An outside-range edit and undo invalidates both capture and later native admission."""
    clip = _original_clip(target)

    def edit_and_undo():
        note = clip.get_notes_by_id((4,))[0]
        note.velocity = 33.0
        clip._notify_notes_changed()
        note.velocity = 100.0
        clip._notify_notes_changed()

    if at_capture:
        original = clip.get_notes_extended

        def during_read(**kwargs):
            result = original(**kwargs)
            edit_and_undo()
            return result

        monkeypatch.setattr(clip, "get_notes_extended", during_read)
        call(target, "sunny_legacy_finish", target.scope)
        captured = call(target, "sunny_legacy_scope", {**target.scope, "scope_id": None})
        assert captured["outcome"] == "declined"
        assert not clip._note_listeners
    else:
        _fresh_scope(target)
        edit_and_undo()
        declined = call(target, "sunny_legacy_prepare", intent(target))
        assert declined["outcome"] == "declined" and declined["started_calls"] == 0
    assert clip.get_notes_by_id((4,))[0].velocity == 100.0
    assert target.live.song.tempo == 120.0


@pytest.mark.parametrize("target", [(11, 0, 0)], indirect=True)
def test_live11_fixed_original_note_range_does_not_expand_with_owned_markers(target):
    """Changing a marker is an owned scalar edit, not new whole-population authority."""
    clip = _original_clip(target)
    _fresh_scope(target)
    clip_path = "song/tracks/0/clip_slots/0/clip"
    result = execute(
        target,
        intent(
            target, command={"type": "set", "path": clip_path, "name": "end_marker", "args": [8.0]}
        ),
    )
    assert result["outcome"] == "acknowledged", result
    graph = target.registry._legacy.scopes[target.scope["scope_id"]]["graph"]
    node = graph.node(clip_path)
    assert node["note_boundary"]["time_span"] == 4.0 and clip.end_marker == 8.0
    assert [note["note_id"] for note in graph.observe_notes(node)] == [1, 2]
    outside = intent(
        target,
        2,
        {
            "type": "call",
            "path": clip_path,
            "name": "add_new_notes",
            "args": [{"notes": [_note(60, 4.0)]}],
        },
    )
    declined = call(target, "sunny_legacy_prepare", outside)
    assert declined["outcome"] == "declined" and declined["started_calls"] == 0


@pytest.mark.parametrize("target", [(11, 0, 0)], indirect=True)
def test_live11_inconsistent_id_readback_is_partial_and_never_replayed(target, monkeypatch):
    """A real returned insertion followed by missing-ID proof stays indeterminate."""
    clip = _original_clip(target)
    _fresh_scope(target)
    original_add, original_by_id = clip.add_new_notes, clip.get_notes_by_id
    effects = []

    def insert(specifications):
        effects.append(tuple(specifications))
        return original_add(specifications)

    monkeypatch.setattr(clip, "add_new_notes", insert)
    monkeypatch.setattr(clip, "get_notes_by_id", lambda identities: original_by_id(()))
    request = intent(
        target,
        command={
            "type": "call",
            "path": "song/tracks/0/clip_slots/0/clip",
            "name": "add_new_notes",
            "args": [{"notes": [_note(60, 1.0)]}],
        },
    )
    result = execute(target, request)
    assert result["outcome"] == "partial"
    assert result["started_calls"] == result["returned_calls"] == 1
    assert call(target, "sunny_legacy_operation", token(request)) == result
    assert call(target, "sunny_legacy_execute", token(request)) == result
    assert len(effects) == 1 and original_by_id((5,))[0].start_time == 1.0


@pytest.mark.parametrize("target", [(11, 1, 0)], indirect=True)
def test_supported_full_population_error_never_falls_back_to_permissive_range(target, monkeypatch):
    """Only an observed API floor selects legacy access; host getter failure stays a decline."""
    clip = _original_clip(target)

    def full_error():
        raise RuntimeError("Native complete population getter failed")

    monkeypatch.setattr(clip, "get_all_notes_extended", full_error)
    monkeypatch.setattr(clip, "get_notes_extended", lambda **_kwargs: pytest.fail("range fallback"))
    call(target, "sunny_legacy_finish", target.scope)
    captured = call(target, "sunny_legacy_scope", {**target.scope, "scope_id": None})
    assert captured["outcome"] == "declined"
    assert "Native complete population getter failed" in captured["error"]
    assert not clip._note_listeners


@pytest.mark.parametrize("target", [(11, 0, 0), (11, 1, 0)], indirect=True)
@pytest.mark.parametrize("readback", ["population", "ids"])
def test_insert_readback_listener_drift_cannot_be_erased_as_the_owned_event(
    target, monkeypatch, readback
):
    """A changed and restored original note during getters cannot yield a stale ACK."""
    clip = _original_clip(target)
    _fresh_scope(target)
    original_by_id = clip.get_notes_by_id
    method = (
        "get_notes_by_id"
        if readback == "ids"
        else "get_notes_extended"
        if target.live.application.version_tuple() < (11, 1)
        else "get_all_notes_extended"
    )
    original_read = getattr(clip, method)

    def drift(*args, **kwargs):
        result = original_read(*args, **kwargs)
        old_note = original_by_id((1,))[0]
        old_note.velocity = 33.0
        clip._notify_notes_changed()
        old_note.velocity = 100.0
        clip._notify_notes_changed()
        return result

    monkeypatch.setattr(clip, method, drift)
    request = intent(
        target,
        command={
            "type": "call",
            "path": "song/tracks/0/clip_slots/0/clip",
            "name": "add_new_notes",
            "args": [{"notes": [_note(60, 1.0)]}],
        },
    )
    result = execute(target, request)
    assert result["outcome"] == "partial"
    assert result["started_calls"] == result["returned_calls"] == 1
    assert "Native note population changed during readback" in result["error"]
    assert call(target, "sunny_legacy_operation", token(request)) == result
    assert call(target, "sunny_legacy_execute", token(request)) == result
    assert original_by_id((1,))[0].velocity == 100.0
    assert tuple(note.note_id for note in original_by_id((1, 2, 3, 4, 5))) == (1, 2, 3, 4, 5)


def test_a_scope_whose_client_is_gone_is_released_and_its_receipts_stay(target):
    """A client that died without finish leaves no listeners and uses up no room."""
    authority = target.registry._legacy
    clip_command = {
        "type": "call",
        "path": "song/tracks/0/clip_slots/0",
        "name": "create_clip",
        "args": [4.0],
    }
    done = intent(target, command=clip_command)
    receipt = execute(target, done)
    assert receipt["outcome"] == "acknowledged", receipt
    waiting = intent(target, 2)
    assert call(target, "sunny_legacy_prepare", waiting)["outcome"] == "prepared"
    clip = target.live.song.tracks[0].clip_slots[0].clip
    assert len(clip._note_listeners) == 1
    assert target.registry.workflow_open is True
    target.remote.close()
    assert target.peer.check() is False
    assert target.registry.workflow_open is False
    left, right = socket.socketpair()
    peer = PeerControl(left)
    peer.phase("native")
    try:
        with peer_scope(peer):
            # Questions about the workflow itself still find it.
            assert call(target, "sunny_legacy_operation", token(done)) == receipt
            assert len(authority.scopes) == 1
            fresh = call(target, "sunny_legacy_scope", {**target.scope, "scope_id": None})
            assert fresh["outcome"] == "ready", fresh
            assert set(authority.scopes) == {fresh["scope_id"]}
            graph = authority.scopes[fresh["scope_id"]]["graph"]
            assert authority.used_nodes == graph.identity_count
            assert authority.reserved_nodes == 0
            assert len(clip._note_listeners) == 1  # of the new scope
            assert call(target, "sunny_legacy_operation", token(done)) == receipt
            ended = call(target, "sunny_legacy_operation", token(waiting))
            assert ended["outcome"] == "declined" and ended["started_calls"] == 0
            assert call(target, "sunny_legacy_scope", target.scope)["outcome"] == "unknown_scope"
    finally:
        peer.close()
        left.close()
        right.close()


def test_a_client_that_lost_its_connection_is_told_why_it_cannot_continue(target):
    """The scope that a request names is answered before it is released."""
    assert execute(target, intent(target))["outcome"] == "acknowledged"
    target.remote.close()
    assert target.peer.check() is False
    left, right = socket.socketpair()
    peer = PeerControl(left)
    peer.phase("native")
    try:
        with peer_scope(peer):
            reply = call(target, "sunny_legacy_scope", target.scope)
            assert reply["outcome"] == "declined" and "peer" in reply["error"], reply
            assert not target.registry._legacy.scopes
    finally:
        peer.close()
        left.close()
        right.close()


@pytest.mark.parametrize("limit", ["operations", "nodes", "bytes", "token"])
@pytest.mark.parametrize("family", ["legacy", "ordinary"])
def test_an_expected_refusal_writes_no_traceback(target, monkeypatch, caplog, family, limit):
    """Live's log keeps tracebacks for faults."""
    request = intent(
        target, command={"type": "call", "path": "song", "name": "create_scene", "args": [0]}
    )
    if family == "ordinary":
        if limit in ("nodes", "bytes"):
            pytest.skip("Only the legacy operations have this limit")
        request = {
            **{key: value for key, value in target.scope.items() if key != "scope_id"},
            "operation_id": "e" * 32,
            "action": "create",
            "payload": {"track_index": 0, "slot_index": 0, "clip_end": 4.0, "notes": []},
        }
    authority = target.registry._legacy
    if limit == "operations":
        monkeypatch.setattr(legacy, "MAX_OPERATIONS", 0)
        for number in range(4096):
            target.registry._operations[str(number)] = {}
    elif limit == "nodes":
        monkeypatch.setattr(legacy, "MAX_NODES", authority.used_nodes)
    elif limit == "bytes":
        monkeypatch.setattr(legacy, "MAX_BYTES", authority.used_bytes)
    else:
        target.registry._operations[request["operation_id"]] = {"journal": {}}
    response = target.handler.handle(
        {
            "bridge_protocol_version": BRIDGE_PROTOCOL_VERSION,
            "type": "call",
            "path": "song",
            "name": f"sunny_{family}_prepare",
            "args": [request],
        }
    )
    assert response["success"] is False, response
    assert not [record for record in caplog.records if record.exc_info], caplog.text


def _author_part(index, name="Part"):
    """A Track, its name, a Clip and notes, then one more write in the same workflow."""
    slot = f"song/tracks/{index}/clip_slots/0"
    return [
        {"type": "call", "path": "song", "name": "create_midi_track", "args": [index]},
        {"type": "set", "path": f"song/tracks/{index}", "name": "name", "args": [name]},
        {"type": "call", "path": slot, "name": "create_clip", "args": [4.0]},
        {
            "type": "call",
            "path": slot + "/clip",
            "name": "add_new_notes",
            "args": [{"notes": [_note(60)]}],
        },
        {"type": "set", "path": slot + "/clip", "name": "name", "args": ["Melody"]},
    ]


def _run_part(target, index):
    for number, command in enumerate(_author_part(index), 1):
        result = execute(target, intent(target, number, command))
        assert result["outcome"] == "acknowledged", (command, result)


def test_a_part_is_written_beside_midi_tracks_whose_outputs_list_it_later(target):
    """Live lists the new Track, its name and its note event one turn after each call."""
    song = target.live.song
    _run_part(target, 2)
    assert [item.display_name for item in song.tracks[0].available_output_routing_types] == [
        song.tracks[1].name,
        "Part",
        "No Output",
    ]
    clip = song.tracks[2].clip_slots[0].clip
    assert clip.name == "Melody" and len(clip.get_all_notes_extended()) == 1


@pytest.mark.parametrize("edit", ["route", "note"])
def test_an_edit_while_live_settles_is_not_taken_as_sunnys_own(target, monkeypatch, edit):
    """Another change in the turns after a call leaves the operation partial."""
    song = target.live.song
    for number, command in enumerate(_author_part(2)[:3], 1):
        assert execute(target, intent(target, number, command))["outcome"] == "acknowledged"
    advance = type(song).advance_turn
    edits = []

    def advance_with_edit(self):
        advance(self)
        if edits:
            return
        edits.append(edit)
        if edit == "route":
            track = song.tracks[0]
            track.output_routing_type = track.available_output_routing_types[0]
        else:
            song.tracks[2].clip_slots[0].clip.add_new_notes(
                (target.live.module.Clip.MidiNoteSpecification(**_note(72)),)
            )

    monkeypatch.setattr(type(song), "advance_turn", advance_with_edit)
    command = _author_part(2)[3]
    if edit == "route":
        command = {"type": "set", "path": "song/tracks/2", "name": "name", "args": ["Other"]}
    result = execute(target, intent(target, 4, command))
    assert result["outcome"] == "partial", result
    assert result["started_calls"] == result["returned_calls"] == 1


def _edit_in_the_next_turn(target, monkeypatch, edit):
    """Let the user change something in the first turn after the next native call."""
    song = type(target.live.song)
    advance = song.advance_turn
    edits = [edit]

    def advance_with_edit(self):
        advance(self)
        if edits:
            edits.pop()()

    monkeypatch.setattr(song, "advance_turn", advance_with_edit)


@pytest.mark.parametrize("path", ["song/tracks/0", "song/return_tracks/0"])
def test_a_user_name_given_while_live_settles_is_not_taken_as_sunnys_own(target, monkeypatch, path):
    """The name that was just written belongs to the user again, also for the next write."""
    song = target.live.song
    obj = song.tracks[0] if "/tracks/" in path else song.return_tracks[0]
    _edit_in_the_next_turn(target, monkeypatch, lambda: setattr(obj, "name", "Mine"))
    command = {"type": "set", "path": path, "name": "name", "args": ["Sunny"]}
    result = execute(target, intent(target, command=command))
    assert result["outcome"] == "partial" and "'name' was changed" in result["error"], result
    again = call(target, "sunny_legacy_prepare", intent(target, 2, {**command, "args": ["Next"]}))
    assert again["outcome"] == "declined" and "Mine" in obj.name, again


@pytest.mark.parametrize("name", ["type", "channel"])
def test_a_user_route_chosen_while_live_settles_is_not_taken_as_sunnys_own(
    target, monkeypatch, name
):
    """The output that was just written is compared with what it read at once."""
    track = target.live.song.tracks[0]
    handler = target.handler
    attribute = f"available_output_routing_{name}s"
    if name == "channel":
        track.insert_device("Operator", 0)
        external = next(
            item for item in track.available_output_routing_types if item.display_name == "Ext. Out"
        )
        track.output_routing_type = external
        target.scope["scope_id"] = call(
            target, "sunny_legacy_scope", {**target.scope, "scope_id": None}
        )["scope_id"]
    options = getattr(track, attribute)
    assert len(options) > 1
    current = getattr(track, f"output_routing_{name}")
    wanted = next(option for option in options if option != current)
    _edit_in_the_next_turn(
        target, monkeypatch, lambda: setattr(track, f"output_routing_{name}", current)
    )
    args = [handler._routing_dictionary(wanted, attribute)]
    if name == "channel":
        args.insert(
            0,
            handler._routing_dictionary(
                track.output_routing_type, "available_output_routing_types"
            ),
        )
    command = {
        "type": "call",
        "path": "song/tracks/0",
        "name": f"sunny_set_output_routing_{name}",
        "args": args,
    }
    result = execute(target, intent(target, command=command))
    assert result["outcome"] == "partial", result
    assert f"routing {name} was changed" in result["error"]
    assert getattr(track, f"output_routing_{name}") == current


@pytest.mark.parametrize("step", [0, 1, 3])
def test_an_effect_is_recorded_although_its_peer_leaves_while_live_settles(
    target, monkeypatch, step
):
    """A lost reply is answered from the journal; nothing more is written without a peer."""
    commands = _author_part(2)
    for number, command in enumerate(commands[:step], 1):
        assert execute(target, intent(target, number, command))["outcome"] == "acknowledged"
    song = target.live.song
    advance = type(song).advance_turn

    def leave(self):
        target.remote.close()
        target.peer.check()
        advance(self)

    request = intent(target, step + 1, commands[step])
    assert call(target, "sunny_legacy_prepare", request)["outcome"] == "prepared"
    monkeypatch.setattr(type(song), "advance_turn", leave)
    result = call(target, "sunny_legacy_execute", token(request))
    assert target.peer.check() is False
    assert result["outcome"] == "acknowledged", result
    assert call(target, "sunny_legacy_operation", token(request)) == result


def test_a_second_return_is_created_named_and_fed(target):
    """Live adds a Send to the earlier Return too, and Sends follow their Return's name."""
    song = target.live.song
    earlier = song.return_tracks[0].mixer_device.sends[0]
    send = "song/tracks/0/mixer_device/sends/1"
    commands = [
        {"type": "call", "path": "song", "name": "create_return_track", "args": []},
        {"type": "set", "path": "song/return_tracks/1", "name": "name", "args": ["Room"]},
        {"type": "set", "path": send, "name": "display_value", "args": [-6.0]},
        {"type": "set", "path": "song/return_tracks/0", "name": "name", "args": ["Hall"]},
        {"type": "set", "path": send.replace("/1", "/0"), "name": "display_value", "args": [-12.0]},
    ]
    for number, command in enumerate(commands, 1):
        result = execute(target, intent(target, number, command))
        assert result["outcome"] == "acknowledged", (command, result)
    for track in (*song.tracks, *song.return_tracks):
        assert [item.name for item in track.mixer_device.sends] == ["A-Hall", "B-Room"]
    assert song.return_tracks[0].mixer_device.sends[0] is earlier
    assert [round(item.display_value, 6) for item in song.tracks[0].mixer_device.sends] == [
        -12.0,
        -6.0,
    ]


def test_a_changed_send_is_not_taken_for_the_rename_of_its_return(target, monkeypatch):
    """Only the two names follow a Return; a level that moved meanwhile stops the workflow."""
    song = target.live.song
    name_sends = type(song).name_sends

    def with_edit(self, returned):
        name_sends(self, returned)
        self.tracks[1].mixer_device.sends[0]._value = 0.75

    monkeypatch.setattr(type(song), "name_sends", with_edit)
    command = {"type": "set", "path": "song/return_tracks/0", "name": "name", "args": ["Hall"]}
    result = execute(target, intent(target, command=command))
    assert result["outcome"] == "partial" and "before-state changed" in result["error"], result


def _turns(target, number, command):
    """Execute one command and count the turns of Live that it took."""
    song = target.live.song
    before = song.turns
    assert execute(target, intent(target, number, command))["outcome"] == "acknowledged"
    return song.turns - before


def test_the_wait_for_live_ends_once_every_other_output_lists_the_track(target, monkeypatch):
    """A visible change ends the wait; without one it lasts the whole limit."""
    song = target.live.song
    advance = type(song).advance_turn
    song.turns = 0

    def counted(self):
        self.turns += 1
        advance(self)

    monkeypatch.setattr(type(song), "advance_turn", counted)
    create, name, *_ = _author_part(2)
    assert _turns(target, 1, create) == 1
    assert _turns(target, 2, name) == 1
    insert = {"type": "call", "path": "", "name": "insert_device", "args": ["Operator"]}
    # Nothing shows that Live has finished with an instrument.
    for number, index in ((3, 0), (4, 1), (5, 2)):
        command = {**insert, "path": f"song/tracks/{index}"}
        assert _turns(target, number, command) == legacy.SETTLE_TURNS
    # No output lists MIDI Tracks any more, so none can show the new name.
    assert _turns(target, 6, {**name, "args": ["Other"]}) == legacy.SETTLE_TURNS


def test_a_track_that_is_never_listed_costs_only_the_whole_limit(target, monkeypatch):
    """The early end is not a new condition for success."""
    song = target.live.song
    song.turns = 0
    advance = type(song).advance_turn

    def counted(self):
        self.turns += 1
        advance(self)

    monkeypatch.setattr(type(song), "advance_turn", counted)
    monkeypatch.setattr(legacy.LegacyAuthority, "_track_is_listed", lambda *arguments: False)
    assert _turns(target, 1, _author_part(2)[0]) == legacy.SETTLE_TURNS


def test_an_edit_between_prepare_and_execute_declines_before_the_native_call(target):
    """The graph is verified immediately before the call, whatever prepare saw."""
    song = target.live.song
    request = intent(target)
    assert call(target, "sunny_legacy_prepare", request)["outcome"] == "prepared"
    song.create_midi_track(-1)
    result = call(target, "sunny_legacy_execute", token(request))
    assert result["outcome"] == "declined" and result["started_calls"] == 0, result
    assert song.tempo == 120.0


def test_a_value_that_live_changes_with_a_written_one_is_retained(target, monkeypatch):
    """A later check of all values accepts the coupling, but no edit by somebody else."""
    song = target.live.song
    mixer = song.tracks[0].mixer_device
    path = "song/tracks/0/mixer_device/volume"
    parameter = type(mixer.volume)
    follows = [0.75, 0.25]
    written = parameter.display_value._setter

    def write(self, value):
        written(self, value)
        if self is mixer.volume:
            mixer.panning._value = follows.pop()

    monkeypatch.setattr(parameter, "display_value", parameter.display_value.setter(write))
    command = {"type": "set", "path": path, "name": "display_value", "args": [-6.0]}
    assert execute(target, intent(target, 1, command))["outcome"] == "acknowledged"
    assert mixer.panning.value == 0.25
    graph = target.registry._legacy.scopes[target.scope["scope_id"]]["graph"]
    graph.verify(values=True)
    assert graph.encoded_bytes == graph.encoded_size()
    mixer.panning._value = -0.5
    command = {**command, "args": [-12.0]}
    assert execute(target, intent(target, 2, command))["outcome"] == "acknowledged"
    with pytest.raises(RuntimeError, match="mixer_device/panning"):
        graph.verify(values=True)


def test_a_scope_with_an_open_workflow_answers_only_its_own_peer(target):
    """Another connection cannot continue a deployment, and finds that out before a write."""
    assert execute(target, intent(target))["outcome"] == "acknowledged"
    scope = {**target.scope}
    kept = call(target, "sunny_legacy_scope", scope)
    assert kept["outcome"] == "ready" and kept["workflow_id"] == "c" * 32
    left, right = socket.socketpair()
    other = PeerControl(left)
    other.phase("native")
    with peer_scope(other):
        assert call(target, "sunny_legacy_scope", scope)["outcome"] == "declined"
    other.close()
    left.close()
    right.close()


def test_a_clip_that_the_user_coloured_is_not_deleted(target):
    """Every property that the user can see guards a Clip against its deletion."""
    slot = "song/tracks/0/clip_slots/0"
    create = {"type": "call", "path": slot, "name": "create_clip", "args": [4.0]}
    assert execute(target, intent(target, 1, create))["outcome"] == "acknowledged"
    native = target.live.song.tracks[0].clip_slots[0]
    native.clip.color = 16711680
    delete = {"type": "call", "path": slot, "name": "delete_clip", "args": []}
    refused = call(target, "sunny_legacy_prepare", intent(target, 2, delete))
    assert refused["outcome"] == "declined" and native.has_clip, refused
