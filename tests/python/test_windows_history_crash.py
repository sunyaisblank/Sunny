"""Kill the real Windows server at durable steps, fill its disk and change its volume."""

from __future__ import annotations

import contextlib
import ctypes
import os
import re
import shutil
from contextlib import contextmanager
from pathlib import Path

import pytest

if os.name != "nt":
    pytest.skip("Windows durable-call boundaries", allow_module_level=True)

from ledger_records import read_ledger
from test_deployment_slices import COMPILE, Project, Steps, client_port, ledger
from test_live_end_to_end import _McpClient, _sunny_mcp_binary, bridge  # noqa: F401
from test_mcp_realization_workflow import NativeWorkflow, _author, _ok, _realize, _revision
from windows_boundaries import Boundaries, Substitutions

PIANO = {"name": "Piano", "instrument_type": 47}
CREATE = "sunny_managed_create_clip"
LEDGER_COMMIT = [
    ("discard", "temporary"),
    ("write", "temporary"),  # 17 bytes: a torn prefix exists after this call
    ("write", "temporary"),
    ("flush", "temporary"),
    ("retain", "temporary"),
    ("rename", "ledger"),
    ("flush", "ledger"),
    ("flush", "namespace"),
]


def literal(boundary: tuple[str, str]) -> tuple[str, str]:
    """Name a path by its role; namespaces, process IDs and nonces vary."""
    action, path = boundary
    for pattern, role in (
        (r"[0-9a-f]{32}/\.ledger-tmp-.*", "temporary"),
        (r"[0-9a-f]{32}/ledger\.json", "ledger"),
        (r"[0-9a-f]{32}/\.lock", "lock"),
        (r"[0-9a-f]{32}", "namespace"),
        (r"\.workspace\.json\.sunny-tmp-.*", "workspace temporary"),
        (r"\.workspace\.json\.bak\.sunny-tmp-.*", "backup temporary"),
    ):
        if re.fullmatch(pattern, path):
            return action, role
    return action, path


class Session:
    """One modelled Live with an observed server and the order of its effects."""

    def __init__(self, directory: Path, monkeypatch: pytest.MonkeyPatch) -> None:
        """Record dispatches in the same timeline as the server's durable calls."""
        directory.mkdir()
        self.workflow = NativeWorkflow(directory, monkeypatch)
        self.timeline: list[tuple[str, str]] = []
        registry = self.workflow.surface._managed_registry
        dispatch = registry.dispatch

        def observed(name, args):
            self.timeline.append(("dispatch", name))
            return dispatch(name, args)

        monkeypatch.setattr(registry, "dispatch", observed)

    @contextmanager
    def server(self, kill_at: int | None = None):
        """Attach before any workspace step; the workspace opens through its tool."""
        with self.workflow.process() as client:
            boundaries = Boundaries(
                client._process.pid,
                self.workflow.directory,
                lambda boundary: self.timeline.append(literal(boundary)),
                kill_at,
            )
            try:
                yield client, boundaries
            except (AssertionError, OSError):
                if boundaries.killed is None:
                    raise
            finally:
                with contextlib.suppress(OSError):  # A killed server has no reader.
                    client._process.stdin.close()
                boundaries.join()

    def ledger(self) -> dict:
        """Parse the bytes on disk independently of the product reader."""
        return read_ledger(self.workflow.history_ledger())

    def creations(self) -> int:
        """Count native mutations that reached the modelled Live."""
        return self.workflow.managed_calls.count(CREATE)


@contextmanager
def session(directory: Path):
    """Own one isolated Live, listener and workspace directory."""
    with pytest.MonkeyPatch.context() as patch:
        owned = Session(directory, patch)
        try:
            yield owned
        finally:
            owned.workflow.close()


def author_realize_and_save(client, owned: Session) -> None:
    """Initialize history, save, fence, dispatch, record evidence and save again."""
    _author(client, owned.workflow)
    assert _realize(client, "project_realization_create")["success"]
    _ok(client, "workspace_save", path=owned.workflow.server_workspace)


def verify_reopened(owned: Session, killed: tuple[str, str]) -> None:
    """The disk holds the old or the new state, and no effect can happen twice."""
    workflow, before = owned.workflow, owned.creations()
    assert before <= 1
    if not workflow.workspace.exists():
        # The first save never committed, so nothing refers to its namespace.
        assert before == 0
        with workflow.process() as client:
            _author(client, workflow)
            assert _realize(client, "project_realization_create")["success"]
        assert owned.creations() == 1
        return
    attempts = owned.ledger()["attempts"]
    assert len(attempts) <= 1 and len(attempts) >= before, "A dispatch without its fence"
    directory = workflow.history_ledger().parent
    orphans = [path for path in directory.iterdir() if path.name.startswith(".ledger-tmp-")]
    # Windows discards an unpublished temporary with its process. Death between
    # two adjacent calls, creating and marking it or unmarking and renaming it,
    # leaves one. That blocks writes explicitly; it never passes as history.
    exposed = {("discard", "temporary"), ("rename", "ledger")}
    assert len(orphans) == (killed in exposed), (killed, orphans)
    if orphans:
        with workflow.process() as client:
            refused = _realize(client, "project_realization_create")
            assert refused["success"] is False and "orphaned temporary" in refused["error"], refused
        assert owned.creations() == before and owned.ledger()["attempts"] == attempts
        orphans[0].unlink()  # The documented operator step.
    with workflow.process() as client:
        repeated = _realize(client, "project_realization_create")
        if not attempts:
            assert repeated["success"], repeated
            assert owned.creations() == 1
            return
        assert repeated["success"] is False, repeated
        identity = attempts[0]["intent"]["attempt_id"]
        assert repeated["attempt_id"] == identity
        assert repeated["state"] in {"reconciliation_required", "existing_attempt"}, repeated
        assert owned.creations() == before
        reconciled = client.call("project_realization_reconcile", attempt_id=identity)
        assert reconciled["mutation_retried"] is False, reconciled
        if before:
            assert reconciled["receipt"]["outcome"] == "acknowledged", reconciled
        assert _revision(client) >= 1
    assert owned.creations() == before
    assert owned.ledger()["attempts"][0]["intent"] == attempts[0]["intent"]


def test_every_ledger_commit_is_synchronized_before_its_dispatch(tmp_path):
    """The literal call order: file, rename, renamed file, directory, then Live."""
    with session(tmp_path / "observed") as owned:
        with owned.server() as (client, boundaries):
            author_realize_and_save(client, owned)
        assert boundaries.killed is None
        workspace = [
            ("flush", "workspace temporary"),
            ("rename", "workspace.json"),
            ("flush", "."),
        ]
        backup = [
            ("flush", "backup temporary"),
            ("rename", "workspace.json.bak"),
            ("flush", "."),
        ]
        timeline = [
            event for event in owned.timeline if event[0] != "dispatch" or event[1] == CREATE
        ]
        assert timeline == [
            ("flush", "lock"),
            *LEDGER_COMMIT,
            ("flush", "."),
            *workspace,
            *LEDGER_COMMIT,
            ("dispatch", CREATE),
            *LEDGER_COMMIT,
            *backup,
            *workspace,
        ]


def test_process_death_at_each_authoring_boundary_keeps_the_old_or_new_state(tmp_path):
    """Walk every boundary until a run completes without reaching the next one."""
    killed, outcomes = [], set()
    for index in range(100):
        with session(tmp_path / str(index)) as owned:
            with owned.server(kill_at=index) as (client, boundaries):
                author_realize_and_save(client, owned)
            if boundaries.killed is None:
                break
            killed.append(boundaries.killed)
            outcomes.add((owned.workflow.workspace.exists(), owned.creations()))
            verify_reopened(owned, literal(boundaries.killed))
    else:
        pytest.fail("The authoring sequence did not finish")
    # 1 lock, 3 ledger commits, 1 parent, then main, backup and main replacement.
    assert len(killed) == 1 + 3 * len(LEDGER_COMMIT) + 1 + 3 * 3
    assert outcomes == {(False, 0), (True, 0), (True, 1)}


def test_process_death_while_reopening_and_reconciling_never_repeats_the_dispatch(tmp_path):
    """Recovery itself may die at any boundary; the original token stays query-only."""
    killed = []
    for index in range(100):
        with session(tmp_path / str(index)) as owned:
            workflow = owned.workflow
            with workflow.process() as client:
                _author(client, workflow)
                workflow.drop_next_reply = CREATE
                uncertain = _realize(client, "project_realization_create")
                assert uncertain["receipt"]["outcome"] == "indeterminate", uncertain
            identity = uncertain["attempt_id"]
            with owned.server(kill_at=index) as (client, boundaries):
                _ok(client, "workspace_open", path=workflow.server_workspace)
                result = _ok(client, "project_realization_reconcile", attempt_id=identity)
                assert result["receipt"]["outcome"] == "acknowledged"
            if boundaries.killed is None:
                break
            killed.append(literal(boundaries.killed))
            verify_reopened(owned, killed[-1])
            assert owned.creations() == 1
    else:
        pytest.fail("The recovery sequence did not finish")
    assert ("rename", "ledger") in killed and ("flush", "workspace.json") in killed


@pytest.mark.parametrize("index", range(3 * len(LEDGER_COMMIT) + 1))
def test_process_death_at_each_boundary_of_a_deployment_keeps_every_sent_step(
    bridge,  # noqa: F811
    monkeypatch,
    tmp_path,
    index,
):
    """One durable write holds a step's evidence and the next fence; neither exists alone.

    The first write fences the workflow, the second its first step, the third holds the
    evidence of that step and the fence of the second one.
    """
    live, client = bridge
    steps = Steps(monkeypatch, client)
    project = Project(client, parts=1, bars=1)
    workspace = str(tmp_path / "workspace.json")
    _ok(client, "workspace_save", path=workspace)
    boundaries = Boundaries(client._process.pid, tmp_path, lambda boundary: None, index)
    with pytest.raises((AssertionError, OSError)):
        client.call(COMPILE, **project.arguments)
    with contextlib.suppress(OSError):
        client._process.stdin.close()
    boundaries.join()
    assert boundaries.killed is not None
    commit, call = divmod(index, len(LEDGER_COMMIT))
    assert literal(boundaries.killed) == LEDGER_COMMIT[call]
    sent = list(steps.operations)
    assert len(sent) == max(0, commit - 1)

    for orphan in tmp_path.glob("*/.ledger-tmp-*"):
        orphan.unlink()  # The documented operator step.
    workflows = ledger(tmp_path)["legacy_workflows"]
    children = workflows[0]["children"] if workflows else []
    fenced = [child["prepared"]["intent"]["operation_id"] for child in children]
    assert fenced[: len(sent)] == sent, "A step was sent without its fence"
    assert len(fenced) <= len(sent) + 1
    for child, follower in zip(children, children[1:]):
        assert child["evidence"][-1]["outcome"] == "acknowledged", follower

    restarted = _McpClient(_sunny_mcp_binary(), client_port(steps))
    try:
        _ok(restarted, "workspace_open", path=workspace)
        while restarted.call("doctor_ableton").get("read_only_ready") is not True:
            pass
        namespace = ledger(tmp_path)["workspace_namespace"]
        for operation in fenced:
            settled = _ok(
                restarted,
                "legacy_ableton_reconcile",
                workspace_namespace=namespace,
                workflow_id=workflows[0]["workflow_id"],
                operation_id=operation,
            )
            expected = "acknowledged" if operation in sent else "unknown_operation"
            assert settled["receipt"]["outcome"] == expected, settled
            assert settled["history_saved"] is True, settled
        assert steps.operations == sent, "Reconciliation sends nothing"
        if workflows:
            refused = restarted.call(COMPILE, **project.arguments)
            assert refused["success"] is False and steps.operations == sent, refused
            disposed = restarted.call(
                "legacy_ableton_dispose",
                workspace_namespace=namespace,
                workflow_id=workflows[0]["workflow_id"],
                retained_state="Inspected",
            )
            assert disposed["success"] is True, disposed
        assert restarted.call(COMPILE, **project.arguments)["success"] is True
        project.check(live.song.tracks[: len(project.names)])
    finally:
        restarted.close()


def test_a_second_process_cannot_write_history_shared_by_a_copied_workspace(tmp_path, monkeypatch):
    """A copy keeps the original history dependency, so the ledger itself admits one writer."""
    monkeypatch.delenv("SUNNY_WORKSPACE_PATH", raising=False)
    original, copy = tmp_path / "original.json", tmp_path / "copy.json"
    binary = _sunny_mcp_binary()
    owner = _McpClient(binary, 0, host=None)
    other = _McpClient(binary, 0, host=None)
    try:
        assert owner.call("workspace_save", path=str(original))["native_history_available"]
        shutil.copyfile(original, copy)
        assert other.call("workspace_open", path=str(copy))["success"]
        refused = other.call("ordinary_clip_history")
        assert refused["success"] is False and "already has a writer" in refused["error"], refused
        assert owner.call("ordinary_clip_history")["success"]
        owner._process.kill()
        owner._process.wait(10)
        assert other.call("ordinary_clip_history")["success"], "Death must release the writer"
    finally:
        for client in (owner, other):
            with contextlib.suppress(OSError):
                client.close()


@contextmanager
def substituted(workflow: NativeWorkflow):
    """Run the unmodified server with Win32 answers that the test can replace."""
    with workflow.process() as client:
        answers = Substitutions(client._process.pid, workflow.directory)
        try:
            yield client, answers
        finally:
            with contextlib.suppress(OSError):
                client._process.stdin.close()
            answers.join()


def _contents(directory: Path) -> dict[Path, bytes | None]:
    """Read every file; the server holds its writer locks, so only their names count."""
    return {
        path: None if path.name.endswith(".lock") else path.read_bytes()
        for path in directory.rglob("*")
        if path.is_file()
    }


def _raise_pitch(client) -> None:
    _ok(
        client,
        "score_transpose",
        score_id=1,
        region={"start_bar": 1, "end_bar": 1},
        interval={"chromatic": 2, "diatonic": 1},
    )


@pytest.mark.parametrize(
    "refused_call",
    [("write", ".ledger-tmp-"), ("flush", ".ledger-tmp-"), ("write", ".workspace.json.sunny-tmp-")]
    + [("write", ".workspace.json.bak.sunny-tmp-"), ("flush", ".workspace.json.sunny-tmp-")],
    ids=" ".join,
)
def test_full_disk_keeps_the_saved_state_and_dispatches_nothing(tmp_path, refused_call):
    """ERROR_DISK_FULL refuses the change, names the cause and leaves no partial file."""
    action, name = refused_call
    reason = ctypes.FormatError(112).strip().rstrip(".")
    with session(tmp_path / "full") as owned:
        workflow = owned.workflow
        with substituted(workflow) as (client, answers):
            author_realize_and_save(client, owned)
            _raise_pitch(client)
            ledger, saved = workflow.history_ledger(), workflow.workspace
            before = _contents(saved.parent)
            calls = list(workflow.managed_calls)
            answers.full = lambda observed, path: observed == action and name in path
            if name == ".ledger-tmp-":
                refused = _realize(client, "project_realization_update")
            else:
                refused = client.call("workspace_save", path=workflow.server_workspace)
                assert refused["committed"] is False, refused
            answers.full = None
            assert answers.refused and answers.refused[0][0] == action
            assert refused["success"] is False and reason in refused["error"], refused
            changes = [call for call in workflow.managed_calls[len(calls) :] if "update" in call]
            assert changes == [], changes
            after = _contents(saved.parent)
            assert after == before and ledger in after
            # Space returns: the authored change is still in this session.
            _ok(client, "workspace_save", path=workflow.server_workspace)
        with workflow.process() as client:
            updated = _realize(client, "project_realization_update")
            assert updated["success"] and updated["history_saved"], updated
        assert workflow.managed_calls.count("sunny_managed_update_notes") == 1


@pytest.mark.parametrize(
    ("drive_type", "file_system", "reason"),
    [
        (2, None, "fixed local drive"),  # DRIVE_REMOVABLE
        (4, None, "fixed local drive"),  # DRIVE_REMOTE, a mapped network letter
        (3, "ReFS", "NTFS drive"),
        (3, "exFAT", "NTFS drive"),
        (3, "FAT32", "NTFS drive"),
    ],
)
def test_unsupported_volume_keeps_authored_work_but_refuses_native_history(
    tmp_path, drive_type, file_system, reason
):
    """The save is visible and stated as unconfirmed; no history and no dispatch exist."""
    with session(tmp_path / "volume") as owned:
        workflow = owned.workflow
        with substituted(workflow) as (client, answers):
            answers.drive_type, answers.file_system = drive_type, file_system
            _ok(client, "score_create", title="Kept", total_bars=1, parts=[PIANO])
            _ok(client, "create_project", score_id=1)
            saved = client.call("workspace_save", path=workflow.server_workspace)
            assert saved["committed"] and saved["durability_confirmed"] is False, saved
            assert saved["native_history_available"] is False
            assert reason in saved["native_history_error"], saved
            refused = _realize(client, "project_realization_create")
            assert refused["success"] is False and reason in refused["error"], refused
        assert [path.name for path in workflow.workspace.parent.iterdir() if path.is_dir()] == []
        assert b"Kept" in workflow.workspace.read_bytes()
        assert owned.creations() == 0
