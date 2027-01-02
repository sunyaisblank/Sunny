"""Exercise the no-Python Windows doctor through actual owned processes and pipes."""

from __future__ import annotations

import base64
import json
import os
import shutil
import subprocess
import tempfile
from pathlib import Path

import pytest

# The driver bounds every wait it makes, so the sum of its own deadlines bounds
# its wall time. This limit is that sum plus the measured unbounded in-process
# work, so it cannot preempt the driver's own deadline report. Update the terms
# with doctor_test.ps1.
# Each owned exchange (Run) waits at most its deadline plus the 5 s exit, job
# and drain cap of its 12 s cleanup budget: 49 at 8 s, the timeout peer at 6 s,
# log_timeout at 4 s, and two overflow peers and log_many at 20 s; the read-only
# checkpoint exchange is 3 s plus its 5 s cleanup budget.
_EXCHANGES = 49 * (8 + 5) + (6 + 5) + (4 + 5) + 3 * (20 + 5) + (3 + 5)
# Forced bounded timeout (6 s plus 1 s kill wait), suspended admission (0.1 +
# 3 + 2 s), handle isolation (2 + 2 s), four Bootstrap probes (8 s each), the
# exited liveness fixture (30 s), four fixture recoveries (5 s each) and the
# delayed detail sink (0.2 s plus three 0.25 s sleeps).
_LOCAL_WAITS = (6 + 1) + (0.1 + 3 + 2) + (2 + 2) + 4 * 8 + 30 + 4 * 5 + (0.2 + 0.75)
# Opt-in Docker witness: each bounded CLI call adds 1 s for its kill wait.
# Image probe 30 s; 10 s for volume create, seed, foreign run, residual run,
# volume readback, residual rm, foreign rm and volume rm; 5 s for five ps
# reads and the expired identity peer; the real orphan exchange is 12 s plus its
# full 12 s cleanup budget; three recoveries at 10 s. A container cleanup makes
# at most 10 CLI calls (two daemon identity checks of two calls, two ps, and
# inspect and rm for at most two containers), each with its own kill wait.
_DOCKER_WAITS = (30 + 1) + 8 * (10 + 1) + 6 * (5 + 1) + (12 + 12 + 10) + 3 * (10 + 10)
# Unbounded in-process work (parsing, hashing, file I/O, process creation) is
# at most a whole passing run under 20 busy processes on 16 threads: 168-181 s
# in ten runs, 175-200 s earlier.
_IN_PROCESS_WORK = 200
DOCTOR_DRIVER_SECONDS = _EXCHANGES + _LOCAL_WAITS + _DOCKER_WAITS + _IN_PROCESS_WORK


def test_windows_owned_readonly_doctor(record_testsuite_property):
    """Check literal peers, real jobs, NTFS receipts and an available local Docker fixture."""
    powershell = shutil.which("powershell.exe")
    if powershell is None:
        pytest.skip("Windows PowerShell interop is required for owned Windows job witnesses")
    root = Path(__file__).resolve().parents[2]
    driver = (root / "tests/windows/doctor_test.ps1").read_text()
    for placeholder, name in (
        ("__INSTALLER_SOURCE__", "Sunny.ps1"),
        ("__REMOTE_SOURCE__", "SunnyRemote.ps1"),
        ("__CLIENT_SOURCE__", "SunnyClient.ps1"),
        ("__DOCTOR_SOURCE__", "SunnyDoctor.ps1"),
    ):
        driver = driver.replace(
            placeholder, base64.b64encode((root / "tools/windows" / name).read_bytes()).decode()
        )
    temporary = subprocess.check_output(
        [powershell, "-NoProfile", "-NonInteractive", "-Command", "[IO.Path]::GetTempPath()"],
        text=True,
        timeout=10,
    ).strip()
    converter = shutil.which("wslpath")
    if os.name != "nt" and converter is None:
        pytest.skip("Windows path conversion is unavailable")
    local = (
        temporary
        if os.name == "nt"
        else subprocess.check_output([converter, "-u", temporary], text=True).strip()
    )
    with tempfile.TemporaryDirectory(prefix="Sunny-doctor-driver-", dir=local) as directory:
        source = Path(directory) / "test.ps1"
        source.write_text(driver, encoding="utf-8-sig")
        selected = (
            str(source)
            if os.name == "nt"
            else subprocess.check_output([converter, "-w", str(source)], text=True).strip()
        )
        completed = subprocess.run(
            [
                powershell,
                "-NoProfile",
                "-NonInteractive",
                "-ExecutionPolicy",
                "Bypass",
                "-File",
                selected,
            ],
            capture_output=True,
            text=True,
            timeout=DOCTOR_DRIVER_SECONDS,
            check=False,
        )
    assert completed.returncode == 0, completed.stdout + completed.stderr
    report = json.loads(completed.stdout.strip().splitlines()[-1])
    assert report["ssh_executed"] is False and report["native_live_executed"] is False
    assert report["physical_kernel_stalls_tested"] is False
    assert report["incremental_polling_fixtures_passed"] is True
    assert type(report["actual_docker_witness"]) is bool
    record_testsuite_property(
        "actual_windows_docker_orphan_cleanup", report["actual_docker_witness"]
    )
    assert report["passed"] == [
        "fresh_closed_readonly_protocol_and_exact_owned_cleanup",
        "typed_pairing_session_freshness_and_correlated_closed_protocol_refusals",
        "honest_offline_evidence_and_semantic_structured_content",
        "normal_exit_and_trailing_output_are_part_of_readiness",
        "deadline_and_stdout_stderr_bounds_reap_actual_owned_process",
        "actual_descendant_cannot_escape_suspended_owned_job",
        "durable_exact_child_identity_precedes_any_resumed_launcher_code",
        "exclusive_standard_handle_list_preserves_unrelated_caller_pipes",
        "unproved_ownership_and_uncertain_cleanup_preserve_durable_evidence",
        "actual_readonly_checkpoint_denial_cannot_resume_or_leak_owned_child",
        "optin_exclusive_bounded_valid_json_export_and_value_redaction",
        "escaped_duplicate_keys_and_actual_ntfs_hardlinks_refused",
        "exact_verified_release_sources_and_failclosed_recovery_admission",
        "fixed_base64_data_utf8_launcher_holds_verified_bytes_and_propagates_exit",
        "finite_empty_backoff_contiguous_pagination_and_messages_absent_default",
        "reset_rollover_ahead_cursor_and_gap_facts_stay_incomplete_after_progress",
        "strict_log_page_types_fields_timestamps_unicode_and_loss_algebra",
        "poll_deadline_no_retry_retention_caps_and_deliberate_redacted_export",
        "deterministic_continuous_producer_cannot_escape_the_finite_request_cap",
        (
            "actual_local_docker_orphan_exact_cleanup_and_foreign_preservation"
            if report["actual_docker_witness"]
            else "docker_orphan_fixture_not_run_without_preloaded_busybox"
        ),
    ]


@pytest.mark.skipif(os.name != "nt", reason="Windows PowerShell 7 with its antimalware scan")
def test_doctor_reads_a_full_tool_inventory_well_within_its_deadline():
    """PowerShell 7 scans every string method argument, so the parser must not pass the text often.

    One call per JSON string took over 20 s for an inventory of this size on an idle
    machine and about half a second without it.
    """
    pwsh = shutil.which("pwsh")
    if pwsh is None:
        pytest.skip("PowerShell 7 (pwsh) is required for the native doctor")
    schema = {f"field_{index}": {"type": "string"} for index in range(10)}
    tools = [
        {"name": f"tool_{index}", "description": "x" * 250, "inputSchema": schema}
        for index in range(200)
    ]
    doctor = Path(__file__).resolve().parents[2] / "tools/windows/SunnyDoctor.ps1"
    with tempfile.TemporaryDirectory(prefix="Sunny-doctor-inventory-") as directory:
        inventory = Path(directory) / "inventory.json"
        inventory.write_text(json.dumps({"tools": tools}), encoding="utf-8")
        assert inventory.stat().st_size > 110_000
        script = (
            f". '{doctor}'; $watch=[Diagnostics.Stopwatch]::StartNew();"
            f"(ConvertFrom-SunnyDoctorJson ([IO.File]::ReadAllBytes('{inventory}')) $watch 10)"
            ".tools.Count"
        )
        completed = subprocess.run(
            [pwsh, "-NoProfile", "-NonInteractive", "-Command", script],
            capture_output=True,
            text=True,
            timeout=120,
            check=False,
        )
    assert completed.stdout.strip() == "200", completed.stdout + completed.stderr
