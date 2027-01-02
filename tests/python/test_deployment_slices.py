"""One project deployment over several MCP requests, against the offline Live model."""

from __future__ import annotations

import json
import re
import time
from pathlib import Path

import pytest
from ledger_records import read_ledger
from Sunny.legacy import LegacyAuthority
from Sunny.native_control import peer_scope
from test_live_end_to_end import _clip_notes, _McpClient, _sunny_mcp_binary, bridge  # noqa: F401

COMPILE = "project_compile_to_ableton"
# Position and length in sixteenths of the notes of one bar, for four kinds of Part.
RHYTHMS = (
    tuple((step, 1) for step in range(16)),
    ((0, 4), (4, 2), (6, 2), (8, 3), (11, 1), (12, 4)),
    ((0, 8), (8, 8)),
    ((2, 1), (3, 1), (6, 2), (10, 1), (11, 1), (14, 2)),
)
SCALE = (("C", 0), ("D", 2), ("E", 4), ("F", 5), ("G", 7), ("A", 9), ("B", 11))


class Project:
    """An authored project and, independently of Sunny, the notes that Live must hold."""

    def __init__(self, client, parts: int, bars: int) -> None:
        """Author Parts with different rhythms."""
        self.names = [f"Part {index + 1}" for index in range(parts)]
        score = client.call(
            "score_create",
            title="Slices",
            total_bars=bars,
            bpm=96,
            time_sig_num=4,
            time_sig_den=4,
            parts=[{"name": name, "instrument_type": 47} for name in self.names],
        )
        self.score_id = score["score_id"]
        self.part_ids = score["part_ids"]
        self.notes: dict[str, list[tuple[int, float, float]]] = {}
        profiles = []
        for index, (part_id, name) in enumerate(zip(score["part_ids"], self.names)):
            melody, expected = [], []
            for bar in range(bars):
                for number, (start, length) in enumerate(RHYTHMS[index % len(RHYTHMS)]):
                    letter, semitone = SCALE[(index + 3 * bar + number * (1 + index % 3)) % 7]
                    octave = 2 + index % 4
                    melody.append(
                        {
                            "position": {"bar": bar + 1, "beat_n": start, "beat_d": 16},
                            "pitch": {"letter": letter, "accidental": 0, "octave": octave},
                            "duration": {"n": length, "d": 16},
                        }
                    )
                    expected.append((12 * (octave + 1) + semitone, bar * 4 + start / 4, length / 4))
            written = client.call(
                "score_write_melody", score_id=self.score_id, part_id=part_id, melody=melody
            )
            assert written.get("ok") is True, written
            self.notes[name] = sorted(expected)
            profile = client.call("create_timbre_profile", part_id=part_id, name=name)["profile_id"]
            source = client.call(
                "set_sound_source", profile_id=profile, source_type="fm", operator_count=4
            )
            assert source["success"] is True, source
            profiles.append(profile)
        mix = client.call("create_mix_graph", part_ids=score["part_ids"])
        self.arguments = {
            "score_id": self.score_id,
            "timbre_profile_ids": profiles,
            "mix_graph_id": mix["graph_id"],
        }

    def check(self, tracks) -> None:
        """Compare every note of every Part, and nothing else may be there."""
        assert [track.name for track in tracks] == self.names
        for track in tracks:
            assert [slot.has_clip for slot in track.clip_slots][0] is True
            found = _clip_notes(track.clip_slots[0].clip)
            assert sorted(note[:3] for note in found) == self.notes[track.name], track.name
            assert all(0 < note[3] <= 127 and note[4] is False for note in found)


class Steps:
    """Count what reaches Live, and act during one chosen step."""

    def __init__(self, monkeypatch, client) -> None:
        """Observe the authority of the running Remote Script."""
        self.client = client
        self.operations: list[str] = []
        self.cancel_at: int | None = None
        self.scope = None
        dispatch = LegacyAuthority.dispatch

        def observed(authority, name, request):
            self.authority = authority
            if name == "sunny_legacy_execute":
                self.operations.append(request["operation_id"])
                if len(self.operations) == self.cancel_at:
                    self.cancel_at = None
                    self.cancel()
            return dispatch(authority, name, request)

        monkeypatch.setattr(LegacyAuthority, "dispatch", observed)

    def cancel(self) -> None:
        """Cancel the request under way while Live still runs one of its steps."""
        notification = {
            "jsonrpc": "2.0",
            "method": "notifications/cancelled",
            "params": {"requestId": self.client._next_id},
        }
        self.client._process.stdin.write(json.dumps(notification) + "\n")
        self.client._process.stdin.flush()
        time.sleep(0.2)

    def slice(self, project, count: int, tool: str = COMPILE, arguments=None) -> None:
        """Run a call that its client cancels during step number ``count`` from now."""
        self.cancel_at = len(self.operations) + count
        send(self.client, tool, project.arguments if arguments is None else arguments)
        settle(self)


def send(client, tool: str, arguments: dict) -> None:
    """Start a tool call without waiting for its answer."""
    client._next_id += 1
    request = {
        "jsonrpc": "2.0",
        "id": client._next_id,
        "method": "tools/call",
        "params": {"name": tool, "arguments": arguments},
    }
    client._process.stdin.write(json.dumps(request) + "\n")
    client._process.stdin.flush()


def settle(steps: Steps) -> None:
    """Wait until the cancelled call has stopped; the server answers calls in order."""
    deadline = time.monotonic() + 60
    while steps.cancel_at is not None:
        assert time.monotonic() < deadline, "The deployment never reached the step"
        time.sleep(0.01)
    steps.client.call("doctor_ableton")


@pytest.fixture
def slices(bridge, monkeypatch):  # noqa: F811
    """Yield Live, its client, and control over the steps."""
    live, client = bridge
    return live, client, Steps(monkeypatch, client)


def ledger(tmp_path: Path) -> dict:
    """Parse the history on disk."""
    return read_ledger(next(tmp_path.glob("*/ledger.json")))


def only_workflow(tmp_path: Path) -> dict:
    """Return the one deployment in the history."""
    (workflow,) = ledger(tmp_path)["legacy_workflows"]
    return workflow


def test_a_cancelled_deployment_pauses_and_the_same_call_completes_it(
    slices, monkeypatch, tmp_path
):
    """A slice's lost reply changes nothing; each step runs once and its evidence is durable."""
    live, client, steps = slices
    project = Project(client, parts=3, bars=2)
    # What a continued call checks must hold after each of Sunny's own writes.
    execute = LegacyAuthority._execute

    def verified(authority, record):
        scope = record["scope"]
        journal = yield from execute(authority, record)
        scope["graph"].verify(values=True, admission=False)
        graph = scope["graph"]
        assert graph.encoded_bytes == graph.encoded_size()
        return journal

    monkeypatch.setattr(LegacyAuthority, "_execute", verified)
    for sent in (7, 40):
        steps.slice(project, count=sent - len(steps.operations))
        assert len(steps.operations) == sent, "The step under way ends; no other one starts"
        workflow = only_workflow(tmp_path)
        assert workflow["state"] == "unresolved"
        assert [child["prepared"]["intent"]["operation_id"] for child in workflow["children"]] == (
            steps.operations
        )
        assert all(
            child["evidence"][-1]["outcome"] == "acknowledged" for child in workflow["children"]
        )
    done = client.call(COMPILE, **project.arguments, detail="full")
    assert done["success"] is True, done.get("error")
    assert done["deployment"]["status"] == "completed"
    project.check(live.song.tracks)
    workflow = only_workflow(tmp_path)
    assert workflow["state"] == "completed"
    assert len(steps.operations) == len(set(steps.operations)) == len(workflow["children"])
    assert len(done["deployment"]["mutation_journal"]) == len(steps.operations)
    assert steps.authority.scopes == {}, "Live's half is released on completion"


def test_a_cancellation_during_the_last_step_keeps_the_final_check_for_the_next_call(
    slices, tmp_path
):
    """The steps are written, but only the next call may say that the deployment is complete."""
    live, client, steps = slices
    project = Project(client, parts=1, bars=1)
    steps.slice(project, count=5)
    other = client.call(COMPILE, **{**project.arguments, "ppq": 960})
    total = other["total_steps"]
    steps.slice(project, count=total - 5)
    assert len(steps.operations) == total
    assert only_workflow(tmp_path)["state"] == "unresolved", "Written, but not verified yet"
    done = client.call(COMPILE, **project.arguments)
    assert done["success"] is True, done
    assert len(steps.operations) == total
    project.check(live.song.tracks)


def test_the_answer_of_a_deployment_cancelled_while_it_completed_is_kept_for_one_repeat(
    slices, monkeypatch, tmp_path
):
    """Without it, the repeated call would deploy the same project a second time."""
    live, client, steps = slices
    project = Project(client, parts=1, bars=1)
    dispatch = LegacyAuthority.dispatch
    cancelled = []

    def late(authority, name, request):
        if name == "sunny_legacy_finish" and steps.cancel_at is not None:
            cancelled.append(only_workflow(tmp_path)["state"])
            steps.cancel()
            steps.cancel_at = None
        return dispatch(authority, name, request)

    monkeypatch.setattr(LegacyAuthority, "dispatch", late)
    steps.slice(project, count=10_000)
    assert cancelled == ["completed"]
    written = len(steps.operations)
    done = client.call(COMPILE, **project.arguments)
    assert done["success"] is True and done["deployment"]["status"] == "completed", done
    assert len(steps.operations) == written
    project.check(live.song.tracks[: len(project.names)])
    assert client.call(COMPILE, **project.arguments)["success"] is True
    assert len(steps.operations) > written, "A later call is a new deployment"


def test_a_deployment_that_live_cannot_retain_is_refused_before_the_first_write(
    slices, monkeypatch, tmp_path
):
    """Live retains every operation until it restarts, so several deployments share the room."""
    live, client, steps = slices
    project = Project(client, parts=1, bars=1)
    assert client.call(COMPILE, **project.arguments)["success"] is True
    needed = len(steps.operations)
    tracks = len(live.song.tracks)
    monkeypatch.setattr("Sunny.legacy.MAX_OPERATIONS", 2 * needed - 1)
    refused = client.call(COMPILE, **project.arguments)
    assert refused["success"] is False
    assert f"Live has room for {needed - 1} more" in refused["deployment"]["refusal"], refused
    assert len(steps.operations) == needed and len(live.song.tracks) == tracks
    assert only_workflow(tmp_path)["state"] == "completed"
    monkeypatch.setattr("Sunny.legacy.MAX_OPERATIONS", 2 * needed)
    assert client.call(COMPILE, **project.arguments)["success"] is True


@pytest.mark.parametrize(
    ("limit", "left", "needs", "unit"),
    [
        ("MAX_BYTES", "bytes_left", r"about ([\d.]+) MiB in Live's record", 1024 * 1024),
        ("MAX_NODES", "nodes_left", r"about (\d+) more objects", 1),
    ],
)
def test_a_deployment_is_refused_by_what_live_still_has_to_retain_for_it(
    slices, monkeypatch, limit, left, needs, unit
):
    """The estimate covers what Live really uses, and is not much more than that."""
    live, client, steps = slices
    project = Project(client, parts=3, bars=2)
    assert client.call(COMPILE, **project.arguments)["success"] is True
    written, tracks = len(steps.operations), len(live.song.tracks)
    with monkeypatch.context() as patch:
        patch.setattr(f"Sunny.legacy.{limit}", 2_000 * (1 if unit == 1 else 400))
        refusal = client.call(COMPILE, **project.arguments)["deployment"]["refusal"]
    assert len(steps.operations) == written and len(live.song.tracks) == tracks
    estimate = float(re.search(needs, refusal).group(1)) * unit
    free = []
    settle_record = LegacyAuthority._settle_record

    def measured(authority, record):
        free.append(authority._room(record["request"]["scope_id"])[left])
        settle_record(authority, record)

    def remembered(authority, *arguments):
        reply = scope_reply(authority, *arguments)
        if reply["outcome"] == "ready":
            free[:] = [reply[left]]
        return reply

    scope_reply = LegacyAuthority._scope_reply
    monkeypatch.setattr(LegacyAuthority, "_scope_reply", remembered)
    monkeypatch.setattr(LegacyAuthority, "_settle_record", measured)
    assert client.call(COMPILE, **project.arguments)["success"] is True
    needed = free[0] - min(free)
    assert needed <= estimate <= 1.5 * needed, (needed, estimate)


def test_another_deployment_never_replaces_the_one_in_progress(slices):
    """A refusal names the deployment in progress, which then continues."""
    live, client, steps = slices
    project = Project(client, parts=2, bars=1)
    plan = client.call("project_plan_to_ableton", **project.arguments)
    assert plan["success"] is True, plan
    steps.slice(project, count=9)
    for tool, arguments in (
        (COMPILE, {**project.arguments, "ppq": 960}),
        ("project_apply_ableton_plan", {"plan_id": plan["plan_id"]}),
    ):
        refused = client.call(tool, **arguments)
        assert refused["success"] is False
        assert refused["continue_with_same_call"] is False
        assert refused["completed_steps"] == 9
        assert COMPILE in refused["error"] and refused["workflow_id"] in refused["error"]
    session = client.call("doctor_ableton")["session"]
    direct = client.call(
        "legacy_ableton_request",
        command={"type": "set", "path": "song", "name": "tempo", "args": [150.0]},
        **{key: session[key] for key in ("bridge_instance", "document_token")},
    )
    assert direct["success"] is False and "is in progress (9 of" in direct["error"], direct
    assert len(steps.operations) == 9
    done = client.call(COMPILE, **project.arguments)
    assert done["success"] is True, done
    project.check(live.song.tracks)


def test_an_applied_plan_continues_with_the_same_plan_id(slices):
    """A plan stays one-shot, but its deployment may take several calls."""
    live, client, steps = slices
    project = Project(client, parts=2, bars=1)
    plan = {"plan_id": client.call("project_plan_to_ableton", **project.arguments)["plan_id"]}
    steps.slice(project, 20, "project_apply_ableton_plan", plan)
    done = client.call("project_apply_ableton_plan", **plan)
    assert done["success"] is True and done["plan_consumed"] is True, done
    project.check(live.song.tracks)
    again = client.call("project_apply_ableton_plan", **plan)
    assert again["success"] is False and again["plan_consumed"] is True


def edit_notes(live) -> None:
    """Add a note to a finished Clip."""
    clip = next(track.clip_slots[0].clip for track in live.song.tracks if track.clip_slots[0].clip)
    clip.add_new_notes((live.module.Clip.MidiNoteSpecification(60, 0.0, 1.0),))


def rename_track(live) -> None:
    """Rename a Track."""
    live.song.tracks[0].name = "Mine"


def move_fader(live) -> None:
    """Change a value only."""
    live.song.tracks[0].mixer_device.volume.value = 0.1


def add_track(live) -> None:
    """Change the structure of the Set."""
    live.song.create_midi_track(-1)


@pytest.mark.parametrize("edit", [edit_notes, rename_track, move_fader, add_track])
def test_an_edit_between_two_calls_ends_the_deployment_before_anything_is_sent(slices, edit):
    """Every kind of foreign edit is found before the next write."""
    live, client, steps = slices
    project = Project(client, parts=2, bars=1)
    steps.slice(project, count=45)
    with peer_scope(None):
        edit(live)
    live.song.advance_turn()
    ended = client.call(COMPILE, **project.arguments)
    assert ended["success"] is False and "continue_with_same_call" not in ended, ended
    assert "no longer as the deployment left it" in ended["deployment"]["refusal"]
    assert re.search(r"partly written: 45 of \d+ steps", ended["message"]), ended["message"]
    assert "undo" not in ended["message"].lower()
    assert len(steps.operations) == 45
    # Nothing is retained: a repeat is a new deployment, which the open history refuses.
    refused = client.call(COMPILE, **project.arguments)
    assert refused["success"] is False
    assert "partly written" in refused["deployment"]["refusal"]
    assert len(steps.operations) == 45
    assert steps.authority.scopes == {} or all(
        scope["workflow"] is None for scope in steps.authority.scopes.values()
    )


def test_a_changed_project_waits_for_its_original_state(slices):
    """A changed document neither continues nor loses the deployment."""
    live, client, steps = slices
    project = Project(client, parts=1, bars=1)
    steps.slice(project, count=10)
    channel = client.call("get_mix_json", graph_id=project.arguments["mix_graph_id"])["mix_ir"][
        "channels"
    ][0]
    level = {
        "graph_id": project.arguments["mix_graph_id"],
        "channel_id": channel["id"],
    }
    assert client.call("set_channel_level", **level, level_db=-7.0).get("error") is None
    waiting = client.call(COMPILE, **project.arguments)
    assert waiting["state"] == "in_progress" and "project was changed" in waiting["message"]
    assert waiting["continue_with_same_call"] is True
    assert len(steps.operations) == 10


def test_disposition_gives_up_the_deployment_and_releases_live(slices, tmp_path):
    """The next call is a new deployment."""
    live, client, steps = slices
    project = Project(client, parts=1, bars=1)
    steps.slice(project, count=10)
    workflow = only_workflow(tmp_path)
    disposed = client.call(
        "legacy_ableton_dispose",
        workspace_namespace=ledger(tmp_path)["workspace_namespace"],
        workflow_id=workflow["workflow_id"],
        retained_state="Ten steps stay",
    )
    assert disposed["success"] is True, disposed
    assert steps.authority.scopes == {}
    done = client.call(COMPILE, **project.arguments)
    assert done["success"] is True, done
    project.check(live.song.tracks[: len(project.names)])


def test_forty_parts_over_several_calls_reach_live_note_by_note(slices, tmp_path):
    """The size of an orchestral score: about 1,100 steps."""
    live, client, steps = slices
    project = Project(client, parts=40, bars=4)
    calls = 0
    for sent in (50, 100, 150):  # few enough for one call on a slow machine
        steps.slice(project, count=sent - len(steps.operations))
        assert len(steps.operations) == sent
        calls += 1
    while True:
        calls += 1
        answer = client.call(COMPILE, **project.arguments)
        if not answer.get("continue_with_same_call"):
            break
        assert answer["success"] is False and answer["state"] == "in_progress"
        assert answer["completed_steps"] == len(steps.operations)
    assert answer["success"] is True, answer.get("message")
    assert calls >= 4
    assert answer["detail"] == "summary"
    assert answer["part_tracks"] == [
        {"part_id": part, "track_index": index} for index, part in enumerate(project.part_ids)
    ]
    project.check(live.song.tracks)
    workflow = only_workflow(tmp_path)
    assert workflow["state"] == "completed"
    assert len(set(steps.operations)) == len(steps.operations) == len(workflow["children"]) > 1000


def test_forty_parts_with_a_killed_server_between_two_calls(slices, tmp_path):
    """The record is query-only afterwards; nothing is replayed and nothing written is lost."""
    live, client, steps = slices
    project = Project(client, parts=40, bars=4)
    saved = client.call("workspace_save", path=str(tmp_path / "workspace.json"))
    assert saved["durability_confirmed"] is True, saved
    steps.slice(project, count=400)
    workflow = only_workflow(tmp_path)
    before = {track.name: track for track in live.song.tracks}
    port = client_port(steps)
    client._process.kill()
    client._process.wait(10)
    restarted = _McpClient(_sunny_mcp_binary(), port)
    try:
        opened = restarted.call("workspace_open", path=str(tmp_path / "workspace.json"))
        assert opened["success"] is True, opened
        deadline = time.monotonic() + 10
        while restarted.call("doctor_ableton").get("read_only_ready") is not True:
            assert time.monotonic() < deadline
            time.sleep(0.1)
        refused = restarted.call(COMPILE, **project.arguments)
        assert refused["success"] is False and "continue_with_same_call" not in refused
        assert "cannot be continued" in refused["message"]
        assert "partly written: 400 of " in refused["message"]
        assert len(steps.operations) == 400
        assert only_workflow(tmp_path) == workflow
        assert {track.name: track for track in live.song.tracks} == before
        namespace = ledger(tmp_path)["workspace_namespace"]
        last = restarted.call(
            "legacy_ableton_reconcile",
            workspace_namespace=namespace,
            workflow_id=workflow["workflow_id"],
            operation_id=steps.operations[-1],
        )
        assert last["receipt"]["outcome"] == "acknowledged", last
        disposed = restarted.call(
            "legacy_ableton_dispose",
            workspace_namespace=namespace,
            workflow_id=workflow["workflow_id"],
            retained_state="The first Tracks were deleted",
        )
        assert disposed["success"] is True, disposed
        while len(live.song.tracks) > 1:
            live.song.delete_track(0)
        live.song.advance_turn()
        while (answer := restarted.call(COMPILE, **project.arguments)).get(
            "continue_with_same_call"
        ):
            pass
        assert answer["success"] is True, answer.get("message")
        project.check(live.song.tracks[: len(project.names)])
    finally:
        restarted.close()


def client_port(steps: Steps) -> int:
    """Return the port on which the Remote Script listens."""
    return steps.authority.owner._surface._server.bound_port


def insert_note(client, project) -> dict:
    """Add a note, and so an Event identity that an undo keeps reserved."""
    return client.call(
        "score_insert_note",
        score_id=project.score_id,
        part_id=project.part_ids[3],
        bar=1,
        offset={"n": 0, "d": 1},
        pitch={"letter": "C", "accidental": 0, "octave": 6},
        duration={"n": 1, "d": 16},
    )


@pytest.mark.parametrize("bound", [False, True])
def test_an_undone_score_edit_lets_the_deployment_continue(slices, bound):
    """Undo restores the music, not the revision counter or the identities in use."""
    live, client, steps = slices
    project = Project(client, parts=4, bars=1)
    if bound:
        owner = client.call("bind_project", **project.arguments)
        assert owner.get("success") is True or owner.get("ok") is True, owner
    steps.slice(project, count=10)
    edited = insert_note(client, project)
    assert edited.get("ok") is True, edited
    waiting = client.call(COMPILE, **project.arguments)
    assert waiting["state"] == "in_progress" and "project was changed" in waiting["message"]
    assert len(steps.operations) == 10
    undone = client.call("score_undo", score_id=project.score_id)
    assert undone.get("ok") is True, undone
    done = client.call(COMPILE, **project.arguments)
    assert done["success"] is True, done.get("message")
    project.check(live.song.tracks)
    assert len(steps.operations) == len(set(steps.operations))


def test_an_undone_mix_edit_lets_the_deployment_continue(slices):
    """The same for a level that is set back."""
    live, client, steps = slices
    project = Project(client, parts=1, bars=1)
    graph = project.arguments["mix_graph_id"]
    channel = client.call("get_mix_json", graph_id=graph)["mix_ir"]["channels"][0]["id"]
    level = {"graph_id": graph, "channel_id": channel}
    assert client.call("set_channel_level", **level, level_db=-6.0)["success"] is True
    steps.slice(project, count=10)
    assert client.call("set_channel_level", **level, level_db=-7.0)["success"] is True
    assert client.call(COMPILE, **project.arguments)["state"] == "in_progress"
    assert client.call("set_channel_level", **level, level_db=-6.0)["success"] is True
    done = client.call(COMPILE, **project.arguments)
    assert done["success"] is True, done.get("message")
    project.check(live.song.tracks)


@pytest.fixture
def other_workspace(slices, tmp_path):
    """Yield the path of a saved workspace with other music and the same document numbers."""
    author = _McpClient(_sunny_mcp_binary(), 1)
    try:
        project = Project(author, parts=2, bars=2)
        path = tmp_path / "other" / "workspace.json"
        path.parent.mkdir()
        assert author.call("workspace_save", path=str(path))["durability_confirmed"] is True
    finally:
        author.close()
    return path, project


def open_workspace(client, path) -> None:
    """Replace the authored documents."""
    opened = client.call("workspace_open", path=str(path))
    assert opened.get("success") is True, opened


def test_another_workspace_releases_the_paused_deployment(slices, other_workspace, tmp_path):
    """The new workspace deploys; the first one still owns its unfinished record."""
    live, client, steps = slices
    first = tmp_path / "workspace.json"
    project = Project(client, parts=1, bars=1)
    assert client.call("workspace_save", path=str(first))["durability_confirmed"] is True
    steps.slice(project, count=10)
    before = only_workflow(tmp_path)
    path, other = other_workspace
    open_workspace(client, path)
    done = client.call(COMPILE, **{**other.arguments, "ppq": 960})
    assert done["success"] is True, done
    other.check(live.song.tracks[: len(other.names)])
    assert read_ledger(next(tmp_path.glob("*/ledger.json")))["legacy_workflows"] == [before]

    open_workspace(client, first)
    written = len(steps.operations)
    refused = client.call(COMPILE, **project.arguments)
    assert refused["success"] is False and "continue_with_same_call" not in refused
    assert "partly written: 10 of " in refused["message"], refused
    namespace = ledger(tmp_path)["workspace_namespace"]
    workflow = {"workspace_namespace": namespace, "workflow_id": before["workflow_id"]}
    last = client.call("legacy_ableton_reconcile", **workflow, operation_id=steps.operations[9])
    assert last["receipt"]["outcome"] == "acknowledged", last
    disposed = client.call("legacy_ableton_dispose", **workflow, retained_state="Ten steps stay")
    assert disposed["success"] is True, disposed
    assert len(steps.operations) == written
    done = client.call(COMPILE, **project.arguments)
    assert done["success"] is True, done.get("message")
    project.check(live.song.tracks[: len(project.names)])


def complete_unheard(monkeypatch, steps, project) -> int:
    """Deploy, and cancel the call when Live has finished; return the number of steps."""
    dispatch = LegacyAuthority.dispatch

    def late(authority, name, request):
        if name == "sunny_legacy_finish" and steps.cancel_at is not None:
            steps.cancel()
            steps.cancel_at = None
        return dispatch(authority, name, request)

    monkeypatch.setattr(LegacyAuthority, "dispatch", late)
    steps.slice(project, count=10_000)
    monkeypatch.setattr(LegacyAuthority, "dispatch", dispatch)
    return len(steps.operations)


def test_a_kept_answer_is_not_given_for_another_workspace(slices, monkeypatch, other_workspace):
    """The other workspace has a project with the same numbers."""
    live, client, steps = slices
    project = Project(client, parts=2, bars=1)
    written = complete_unheard(monkeypatch, steps, project)
    path, other = other_workspace
    assert other.arguments == project.arguments
    open_workspace(client, path)
    done = client.call(COMPILE, **other.arguments)
    assert done["success"] is True, done
    assert len(steps.operations) > written
    other.check(live.song.tracks[: len(other.names)])


def test_a_kept_answer_is_not_given_for_a_changed_project(slices, monkeypatch):
    """The answer would claim that the new level is in Live."""
    live, client, steps = slices
    project = Project(client, parts=1, bars=1)
    written = complete_unheard(monkeypatch, steps, project)
    graph = project.arguments["mix_graph_id"]
    channel = client.call("get_mix_json", graph_id=graph)["mix_ir"]["channels"][0]["id"]
    client.call("set_channel_level", graph_id=graph, channel_id=channel, level_db=-20.0)
    done = client.call(COMPILE, **project.arguments)
    assert done["success"] is True, done
    assert len(steps.operations) > written


def test_a_kept_answer_is_not_given_for_another_set(slices, monkeypatch):
    """Live shows another document after the deployment."""
    live, client, steps = slices
    project = Project(client, parts=1, bars=1)
    written = complete_unheard(monkeypatch, steps, project)
    steps.authority.owner._document_token = "e" * 32
    assert client.call("doctor_ableton")["success"] is True
    done = client.call(COMPILE, **project.arguments)
    assert done["success"] is True, done
    assert len(steps.operations) > written


LINE_LIMIT = 30_000
EVIDENCE = "project_deployment_evidence"


def line_size(client, tool: str, **arguments) -> tuple[int, dict]:
    """Return the size of the reply as a client receives it, and the answer."""
    response = client._rpc("tools/call", {"name": tool, "arguments": arguments})
    line = json.dumps(response, ensure_ascii=False, separators=(",", ":"))
    return len(line.encode()) + 1, response["result"]["structuredContent"]


@pytest.mark.parametrize(("parts", "bars"), [(1, 1), (4, 8), (20, 4)])
def test_the_default_answers_stay_small_and_keep_every_class(slices, parts, bars):
    """The bound does not depend on the project, and nothing unverified disappears."""
    live, client, steps = slices
    project = Project(client, parts=parts, bars=bars)
    for tool in ("project_validate", "project_plan_to_ableton", COMPILE):
        size, answer = line_size(client, tool, **project.arguments)
        assert size < LINE_LIMIT, tool
        # A slow machine needs more than one call.
        while answer.get("continue_with_same_call"):
            assert answer["state"] == "in_progress", answer
            size, answer = line_size(client, tool, **project.arguments)
            assert size < LINE_LIMIT, tool
    notes = sum(len(part) for part in project.notes.values())
    assert answer["success"] is True and answer["complete"] is False, answer
    assert answer["score"]["notes_verified"] == notes
    assert answer["detail"] == "summary" and EVIDENCE in answer["full_evidence"]
    full = client.call(EVIDENCE, detail="full")["evidence"]
    # Every kind of warning, and every flag that is not true for some Clip, is in the summary.
    kinds = {re.sub(r"\d+|'[^']*'", "#", text) for text in full["warnings"]}
    shown = {
        re.sub(r"\d+|'[^']*'", "#", text)
        for kind in answer["warnings"]["kinds"]
        for text in kind["examples"]
    }
    assert answer["warnings"]["total"] == len(full["warnings"])
    assert answer["warnings"]["kinds_omitted"] == 0
    assert len(shown) == len(kinds) == answer["warnings"]["kinds_total"]
    unverified = {
        name
        for clip in full["postconditions"]["clips"]
        for name, value in clip.items()
        if name.endswith("_verified") and value is not True
    }
    counted = {
        name: group["count"]
        for group in answer["postconditions"]["clips"]["not_verified"]
        for name in group["flags"]
    }
    assert unverified and unverified <= counted.keys()
    assert all(counted[name] == parts for name in unverified)


def test_detail_may_change_between_the_calls_of_one_deployment(slices, tmp_path):
    """It is no part of what identifies the deployment."""
    live, client, steps = slices
    project = Project(client, parts=2, bars=4)
    steps.slice(project, count=10, arguments={**project.arguments, "detail": "summary"})
    steps.slice(project, count=10, arguments={**project.arguments, "detail": "full"})
    steps.slice(project, count=10)
    assert len(steps.operations) == 30
    done = client.call(COMPILE, **project.arguments, detail="full")
    assert done["success"] is True and len(done["deployment"]["mutation_journal"]) == len(
        steps.operations
    )
    assert only_workflow(tmp_path)["workflow_id"] == done["workflow_id"]
    project.check(live.song.tracks)


@pytest.mark.parametrize("detail", ["everything", "", 1, None])
def test_an_unknown_detail_is_refused_before_any_effect(slices, tmp_path, detail):
    """The refusal names the values that exist."""
    live, client, steps = slices
    project = Project(client, parts=1, bars=1)
    plan = client.call("project_plan_to_ableton", **project.arguments)["plan_id"]
    for tool, arguments in (
        (COMPILE, project.arguments),
        ("project_apply_ableton_plan", {"plan_id": plan}),
    ):
        refused = client.call(tool, **arguments, detail=detail)
        assert "detail" in refused["error"], refused
        if isinstance(detail, str):
            assert '"summary"' in refused["error"] and '"full"' in refused["error"]
    assert steps.operations == [] and len(live.song.tracks) == 0
    assert client.call("project_apply_ableton_plan", plan_id=plan)["success"] is True


@pytest.mark.parametrize("by_plan", [False, True])
def test_all_evidence_of_a_finished_deployment_costs_no_second_one(slices, tmp_path, by_plan):
    """Both the evidence tool and the repeated call with full detail only read."""
    live, client, steps = slices
    project = Project(client, parts=2, bars=4)
    tool, arguments = COMPILE, project.arguments
    if by_plan:
        plan = client.call("project_plan_to_ableton", **project.arguments)["plan_id"]
        tool, arguments = "project_apply_ableton_plan", {"plan_id": plan}
    nothing = client.call(EVIDENCE)
    assert nothing["success"] is False and "No project deployment has finished" in nothing["error"]
    done = client.call(tool, **arguments)
    assert done["success"] is True and done["detail"] == "summary"
    written = list(steps.operations)
    evidence = client.call(EVIDENCE, detail="full")
    assert evidence["past_attempt"] is True and evidence["deployment_success"] is True
    assert evidence["tool"] == tool and evidence["arguments"] == arguments
    assert evidence["workflow_id"] == done["workflow_id"] == only_workflow(tmp_path)["workflow_id"]
    journal = evidence["evidence"]["deployment"]["mutation_journal"]
    assert [entry["legacy_receipt"]["intent"]["operation_id"] for entry in journal] == written
    repeated = client.call(tool, **arguments, detail="full")
    assert repeated["already_finished"] is True and "wrote nothing" in repeated["message"]
    assert repeated["deployment"] == evidence["evidence"]["deployment"]
    path = "/deployment/mutation_journal"
    pages, offset = [], 0
    while True:
        page = client.call(EVIDENCE, path=path, offset=offset, limit=7, detail="full")
        pages += page["evidence"]
        offset = page["next_offset"]
        if not page["has_more"]:
            break
    assert pages == journal and page["total"] == len(journal)
    assert "no such path" in client.call(EVIDENCE, path="/nothing")["error"]
    assert steps.operations == written and len(live.song.tracks) == len(project.names)
    assert only_workflow(tmp_path)["state"] == "completed"


def test_the_summary_of_a_failed_deployment_says_what_failed_and_where(slices, monkeypatch):
    """Live refuses one step; the answer leads to its record."""
    live, client, steps = slices
    project = Project(client, parts=4, bars=4)
    execute = LegacyAuthority._execute

    def failing(authority, record):
        if len(steps.operations) == 100:
            raise RuntimeError("Live has no room for this")
        return (yield from execute(authority, record))

    monkeypatch.setattr(LegacyAuthority, "_execute", failing)
    size, failed = line_size(client, COMPILE, **project.arguments)
    assert size < LINE_LIMIT and failed["detail"] == "summary"
    assert failed["success"] is False and failed["state"] == "apply_failed"
    assert "partly written: 100 of " in failed["message"]
    assert failed["unresolved_operation_id"] == steps.operations[-1]
    journal = failed["deployment"]["mutation_journal"]
    assert journal["total"] == 100
    assert journal["counts"]["outcome"]["acknowledged"] == 99
    assert journal["problems"]["total"] == 1
    assert journal["problems"]["examples"][0]["sequence"] == 99
    receipt = client.call(
        "legacy_ableton_reconcile",
        workspace_namespace=failed["workspace_namespace"],
        workflow_id=failed["workflow_id"],
        operation_id=failed["unresolved_operation_id"],
    )
    assert receipt["success"] is True, receipt
    evidence = client.call(EVIDENCE)
    assert evidence["deployment_success"] is False and evidence["evidence"]["success"] is False
    assert len(steps.operations) == 100
