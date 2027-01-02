"""Original approval survives observations, planning and one-shot gateway failures."""

from __future__ import annotations

import copy
import importlib.util
from pathlib import Path

import pytest

KIT = Path(__file__).resolve().parents[2] / "tools/live_qualification"
BRIDGE = "b" * 32
DOCUMENT = "d" * 32
CONTEXT = {"schema_version": 1, "bridge_instance": BRIDGE, "document_token": DOCUMENT}
PLAN_CONTEXT = {"bridge_instance": BRIDGE, "document_token": DOCUMENT}


@pytest.fixture
def helpers(monkeypatch):
    """Import actual maintained helpers without executing their command lines."""
    monkeypatch.syspath_prepend(str(KIT))
    modules = []
    for name in ("common", "host_runner"):
        spec = importlib.util.spec_from_file_location(
            "qualification_origin_" + name, KIT / (name + ".py")
        )
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        modules.append(module)
    return modules


def config():
    """Literal externally retained approval; no native response supplies these tokens."""
    return {
        "scratch_bridge_instance": BRIDGE,
        "scratch_document_token": DOCUMENT,
        "expected_bridge_protocol_version": 47,
        "expected_bridge_source_sha256": "f" * 64,
    }


@pytest.mark.parametrize("value", [None, True, 7, "D" * 32, "d" * 31, "z" * 32])
def test_invalid_original_approval_cannot_be_inferred_from_a_native_observation(helpers, value):
    """Fresh matching-looking observations never fill absent/invalid operator approval."""
    common, _ = helpers
    selected = config()
    selected["scratch_document_token"] = value
    with pytest.raises(ValueError, match="approved original"):
        common.require_primary_context(selected, {"primary_context": CONTEXT})


@pytest.mark.parametrize("field", ["bridge_instance", "document_token", "schema_version", "extra"])
def test_probe_must_join_the_same_original_native_song(helpers, field):
    """Reject either epoch change, typed substitution or an open context envelope."""
    common, _ = helpers
    observed = {"primary_context": dict(CONTEXT), "primary_context_error": None}
    assert common.require_primary_context(config(), observed) == CONTEXT
    observed["primary_context"][field] = True if field == "schema_version" else "c" * 32
    with pytest.raises(RuntimeError, match="identity differs"):
        common.require_primary_context(config(), observed)


class Client:
    """Boundary witness records requested tools; it cannot grant real native authority."""

    def __init__(self, response):
        """Keep one literal boundary result and record every call."""
        self.response = response
        self.calls = []

    def call(self, tool, **arguments):
        """Return the retained witness without retries or native effects."""
        self.calls.append((tool, arguments))
        return self.response


def test_read_only_doctor_arms_only_the_original_approved_epoch(helpers):
    """Wrong B/D, source or typed schema prevents proceeding after the actual doctor call."""
    common, _ = helpers
    identity = {"protocol_version": 47, "source_sha256": "f" * 64}
    report = {
        "success": True,
        "read_only_ready": True,
        "session": dict(CONTEXT),
        "observed_bridge": dict(identity),
        "expected_bridge": dict(identity),
    }
    client = Client(report)
    assert common.prime_native_session(client, config()) == report
    assert client.calls == [("doctor_ableton", {})]
    for change in ("document_token", "bridge_instance", "schema_version", "source"):
        bad = copy.deepcopy(report)
        if change == "source":
            bad["observed_bridge"]["source_sha256"] = "0" * 64
        else:
            bad["session"][change] = 1.0 if change == "schema_version" else "c" * 32
        client = Client(bad)
        with pytest.raises(RuntimeError, match="originally approved session"):
            common.prime_native_session(client, config())
        assert client.calls == [("doctor_ableton", {})]


@pytest.mark.parametrize("nested", ["common", "baseline", "mixer", "send", "song", "retirement"])
def test_each_coordinator_context_is_checked_before_any_apply(helpers, nested):
    """New Part null baseline is legitimate; any retained cohort from another epoch is refused."""
    _, runner = helpers
    plan = {
        "native_context": dict(PLAN_CONTEXT),
        "parts": [
            {"native_baseline": None},
            {
                "native_baseline": {"context": dict(PLAN_CONTEXT)},
                "current_static_mixer_inspection": {"inspection": {"context": dict(PLAN_CONTEXT)}},
            },
        ],
        "retirements": [{"native_baseline": {"context": dict(PLAN_CONTEXT)}}],
        "routing": [{"current_send_inspection": {"inspection": {"context": dict(PLAN_CONTEXT)}}}],
        "current_song_settings_inspection": {"inspection": {"context": dict(PLAN_CONTEXT)}},
    }
    runner.require_plan_origin(plan, config())
    targets = {
        "common": plan["native_context"],
        "baseline": plan["parts"][1]["native_baseline"]["context"],
        "mixer": plan["parts"][1]["current_static_mixer_inspection"]["inspection"]["context"],
        "send": plan["routing"][0]["current_send_inspection"]["inspection"]["context"],
        "song": plan["current_song_settings_inspection"]["inspection"]["context"],
        "retirement": plan["retirements"][0]["native_baseline"]["context"],
    }
    for field in ("schema_version", "extra"):
        targets[nested][field] = 1
        with pytest.raises(RuntimeError, match="original scratch approval"):
            runner.require_plan_origin(plan, config())
        del targets[nested][field]
    targets[nested]["document_token"] = "c" * 32
    client = Client(
        {"success": True, "mutation_dispatched": False, "authority_granted": False, "plan": plan}
    )
    with pytest.raises(RuntimeError, match="original scratch approval"):
        runner.apply(client, {}, config())
    assert client.calls == [("project_realization_plan", {})]


def test_failed_gateway_preserves_stage_receipt_and_never_replays(helpers):
    """An unsent query after an earlier lost execute ACK remains uncertain original evidence."""
    common, _ = helpers
    receipt = {
        "stage": "query",
        "delivery": "not_sent",
        "outcome": "unknown",
        "operation_id": "e" * 32,
        "native_mutation_started": True,
    }
    failed = {"success": False, "receipt": receipt, "error": "ACK unavailable"}
    client = Client(failed)
    command = {"type": "call", "path": "song", "name": "sunny_set_cue", "args": [8.0, "literal"]}
    with pytest.raises(RuntimeError) as error:
        common.legacy_call(client, config(), command)
    assert error.value.args[0]["result"]["receipt"] == receipt
    assert client.calls == [
        (
            "legacy_ableton_request",
            {"command": command, "bridge_instance": BRIDGE, "document_token": DOCUMENT},
        )
    ]


def saved_capture():
    """One Track holding a Drift with a value that Live 12.4.5 rounded when saving."""

    def field(value):
        return {"value": value}

    clip_fields = {
        "name": "Clip",
        "start_marker": 0.0,
        "end_marker": 8.0,
        "loop_start": 0.0,
        "loop_end": 8.0,
        "looping": False,
        "has_envelopes": True,
        "has_groove": False,
        "signature_numerator": 4,
        "signature_denominator": 4,
    }
    note = {
        "pitch": 60,
        "start_time": 0.0,
        "duration": 1.0,
        "velocity": 100.0,
        "mute": False,
        "probability": 1.0,
        "velocity_deviation": 0.0,
        "release_velocity": 64.0,
    }
    modes = ("global_mode", "edit_mode", "oversample", "voice_mode", "voice_count")
    return {
        "tracks": [
            {
                "name": field("Part"),
                "mute": field(False),
                "solo": field(False),
                "clips": [
                    {key: field(value) for key, value in clip_fields.items()}
                    | {"full_notes": {"notes": [{k: field(v) for k, v in note.items()}]}}
                ],
                "devices": [
                    {
                        "class_name": field("Drift"),
                        "parameters": [
                            {"original_name": field(name), "value": field(value)}
                            for name, value in (
                                ("Device On", 1.0),
                                ("First", 0.11318051815032959),
                                ("Second", 0.31225645542144775),
                                ("Zero", 0.0),
                            )
                        ],
                    }
                    | {key: field(0) for key in modes}
                ],
                "mixer": {
                    "volume": {"value": field(0.7)},
                    "panning": {"value": field(0.25)},
                    "sends": [{"value": field(0.5)}],
                },
            }
        ],
        "song": {
            "tempo": field(120.0),
            "signature_numerator": field(4),
            "signature_denominator": field(4),
            "is_playing": field(False),
        },
    }


def test_reopened_set_may_differ_only_by_the_recorded_rounding_of_device_values(helpers):
    """The two values Live rounded are accepted and reported; an equal Set reports none."""
    runner = helpers[1]
    saved, current = saved_capture(), saved_capture()
    assert runner.compare_saved_native(saved, current) == []
    parameters = current["tracks"][0]["devices"][0]["parameters"]
    parameters[1]["value"]["value"] = 0.1131805032491684
    parameters[2]["value"]["value"] = 0.31225648522377014
    rounded = runner.compare_saved_native(saved, current)
    assert [(row["track"], row["device"], row["parameter"]) for row in rounded] == [
        ("Part", 0, "First"),
        ("Part", 0, "Second"),
    ]
    assert rounded[0]["saved"] == 0.11318051815032959
    assert rounded[0]["reopened"] == 0.1131805032491684


@pytest.mark.parametrize(
    "change",
    [
        lambda t: t["devices"][0]["parameters"][1]["value"].update(value=0.113181),
        lambda t: t["devices"][0]["parameters"][3]["value"].update(value=1e-9),
        lambda t: t["devices"][0]["parameters"][1]["original_name"].update(value="Other"),
        lambda t: t["devices"][0]["parameters"].pop(),
        lambda t: t["devices"].clear(),
        lambda t: t["mixer"]["panning"]["value"].update(value=0.25000001),
        lambda t: t["clips"][0]["full_notes"]["notes"][0]["start_time"].update(value=1e-9),
        lambda t: t["name"].update(value="Renamed"),
    ],
    ids=["larger", "from-zero", "renamed", "missing", "no-device", "pan", "note", "track"],
)
def test_any_other_change_after_reopening_is_still_refused(helpers, change):
    """Larger, structural and non-Device differences all remain failures."""
    current = saved_capture()
    change(current["tracks"][0])
    with pytest.raises(AssertionError, match="changed after actual host reopen"):
        helpers[1].compare_saved_native(saved_capture(), current)
