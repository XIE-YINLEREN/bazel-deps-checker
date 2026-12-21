#!/usr/bin/env python3
"""Run real-Bazel CLI and Web API assertions against a copied local fixture."""

import argparse
import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import time

from integration_helpers import (
    free_loopback_port,
    http_json,
    kill_process_group,
    log_excerpt,
    require_pair,
    wait_for_health,
)


TEST_UNUSED = ("//checks/tests:probe_test", "//checks/tests:unused_test_dep")
EXCLUDED_UNUSED = (
    "//checks/excluded:excluded_consumer",
    "//checks/excluded:excluded_unused",
)
WEB_UNUSED = ("//unused:consumer", "//unused:orphan")


def run_checked(command, timeout, description):
    print("  %s" % description)
    process = subprocess.Popen(
        [str(part) for part in command],
        stdin=subprocess.DEVNULL,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        start_new_session=True,
    )
    try:
        stdout, stderr = process.communicate(timeout=timeout)
    except subprocess.TimeoutExpired:
        kill_process_group(process)
        stdout, stderr = process.communicate()
        raise AssertionError(
            "%s timed out after %.1fs\nstdout:\n%s\nstderr:\n%s"
            % (description, timeout, stdout, stderr)
        )
    if process.returncode != 0:
        raise AssertionError(
            "%s exited with code %s\ncommand: %s\nstdout:\n%s\nstderr:\n%s"
            % (description, process.returncode, command, stdout, stderr)
        )
    return stdout, stderr


def run_cli_report(analyzer, bazel, workspace, report_path, target, mode_flag, extra=None):
    command = [
        analyzer,
        "--workspace",
        workspace,
        "--bazel_path",
        bazel,
        "--target",
        target,
        "--format",
        "json",
        "--output",
        report_path,
        "--retry-count",
        "0",
        "--log-level",
        "WARN",
    ]
    if mode_flag:
        command.append(mode_flag)
    if extra:
        command.extend(extra)
    run_checked(command, 300.0, "CLI %s %s" % (mode_flag or "cycle", target))
    try:
        with open(report_path, "r", encoding="utf-8") as stream:
            return json.load(stream)
    except (OSError, json.JSONDecodeError) as error:
        raise AssertionError("CLI did not produce valid JSON report %s: %s" % (report_path, error))


def verify_cycle(analyzer, bazel, workspace, reports):
    document = run_cli_report(
        analyzer, bazel, workspace, reports / "cycle.json", "//cycle/...", None
    )
    try:
        report = document["report"]
        cycles = report["cycles"]
        total = report["total_cycles"]
    except (KeyError, TypeError) as error:
        raise AssertionError("cycle report is missing report/cycles/total_cycles: %s" % error)
    if total < 1 or not cycles:
        raise AssertionError("known //cycle:a <-> //cycle:b cycle was not reported: %r" % document)
    expected_nodes = {"//cycle:a", "//cycle:b"}
    if not any(expected_nodes.issubset(set(cycle.get("path", []))) for cycle in cycles):
        raise AssertionError("known cycle labels were not present in any cycle path: %r" % cycles)


def verify_unused_tests_and_exclude(analyzer, bazel, workspace, reports):
    default_document = run_cli_report(
        analyzer,
        bazel,
        workspace,
        reports / "unused-default.json",
        "//checks/...",
        "--unused",
    )
    require_pair(default_document, EXCLUDED_UNUSED, present=True)
    require_pair(default_document, TEST_UNUSED, present=False)

    tests_document = run_cli_report(
        analyzer,
        bazel,
        workspace,
        reports / "unused-tests.json",
        "//checks/...",
        "--unused",
        extra=["--tests"],
    )
    require_pair(tests_document, TEST_UNUSED, present=True)
    require_pair(tests_document, EXCLUDED_UNUSED, present=True)

    excluded_document = run_cli_report(
        analyzer,
        bazel,
        workspace,
        reports / "unused-excluded.json",
        "//checks/...",
        "--unused",
        extra=["--tests", "--exclude", "//checks/excluded/..."],
    )
    require_pair(excluded_document, TEST_UNUSED, present=True)
    require_pair(excluded_document, EXCLUDED_UNUSED, present=False)


def verify_build_time(analyzer, bazel, workspace, reports):
    document = run_cli_report(
        analyzer,
        bazel,
        workspace,
        reports / "build-time.json",
        "//app:app",
        "--time",
    )
    try:
        report = document["build_time_report"]
    except (KeyError, TypeError) as error:
        raise AssertionError("build-time report is missing build_time_report: %s" % error)
    if report.get("success") is not True:
        raise AssertionError("known cc_binary //app:app build-time analysis failed: %r" % report)
    summary = report.get("summary")
    if not isinstance(summary, dict) or "total_duration_seconds" not in summary:
        raise AssertionError("build-time report has no summary/total_duration_seconds: %r" % report)
    phase_stats = report.get("phase_stats")
    required_phases = {
        "loading_seconds",
        "analysis_seconds",
        "execution_seconds",
        "vfs_seconds",
        "other_seconds",
    }
    if not isinstance(phase_stats, dict) or not required_phases.issubset(phase_stats):
        raise AssertionError("build-time report has incomplete phase_stats: %r" % phase_stats)


def poll_web_task(port, process, task_id, timeout=300.0):
    deadline = time.monotonic() + timeout
    latest = None
    while time.monotonic() < deadline:
        if process.poll() is not None:
            raise AssertionError("Web server exited during task polling with code %s" % process.returncode)
        latest = http_json(port, "GET", "/api/tasks/" + task_id, timeout=5.0)
        status = latest.get("status")
        if status == "completed":
            return latest
        if status in {"failed", "cancelled", "canceled"}:
            raise AssertionError("Web analysis task %s ended as %s: %r" % (task_id, status, latest))
        time.sleep(0.2)
    raise AssertionError("Web analysis task %s did not finish within %.1fs: %r" % (task_id, timeout, latest))


def verify_web_flow(analyzer, bazel, workspace, reports):
    print("  Web API submit/poll/result/SIGTERM")
    port = free_loopback_port()
    log_path = reports / "web-server.log"
    with open(log_path, "w", encoding="utf-8") as log_handle:
        process = subprocess.Popen(
            [
                str(analyzer),
                "--ui",
                "--port",
                str(port),
                "--workspace",
                str(workspace),
                "--bazel_path",
                str(bazel),
                "--retry-count",
                "0",
                "--log-level",
                "WARN",
            ],
            stdin=subprocess.DEVNULL,
            stdout=log_handle,
            stderr=subprocess.STDOUT,
            start_new_session=True,
        )
        try:
            wait_for_health(port, process, timeout=30.0)
            submission = http_json(
                port,
                "POST",
                "/api/analyze",
                payload={
                    "mode": "unused",
                    "workspace_path": str(workspace),
                    "bazel_binary": str(bazel),
                    "target_scope": "//unused/...",
                    "include_tests": False,
                    "force_refresh": True,
                },
                timeout=10.0,
            )
            task_id = submission.get("task_id")
            if not task_id:
                raise AssertionError("Web submission returned no task_id: %r" % submission)
            poll_web_task(port, process, task_id)
            completed = http_json(
                port,
                "GET",
                "/api/tasks/%s?include_result=1" % task_id,
                timeout=10.0,
            )
            result = completed.get("result")
            if not isinstance(result, dict) or result.get("ok") is not True:
                raise AssertionError("completed Web task has no successful full result: %r" % completed)
            require_pair(result["report"], WEB_UNUSED, present=True)

            process.send_signal(signal.SIGTERM)
            try:
                return_code = process.wait(timeout=15.0)
            except subprocess.TimeoutExpired:
                raise AssertionError("Web server did not exit within 15s after SIGTERM")
            if return_code != 0:
                raise AssertionError("Web server exited with code %s after SIGTERM" % return_code)
        except AssertionError as error:
            raise AssertionError("%s\nWeb server log:\n%s" % (error, log_excerpt(log_path)))
        finally:
            kill_process_group(process)


def parse_arguments():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--analyzer", required=True)
    parser.add_argument("--bazel", required=True)
    parser.add_argument("--workspace", required=True)
    arguments = parser.parse_args()
    arguments.analyzer = Path(arguments.analyzer).resolve()
    arguments.bazel = Path(arguments.bazel).resolve()
    arguments.workspace = Path(arguments.workspace).resolve()
    return arguments


def main():
    arguments = parse_arguments()
    reports = arguments.workspace.parent / "reports"
    reports.mkdir(parents=True, exist_ok=True)
    print("Real Bazel integration")
    print("  analyzer: %s" % arguments.analyzer)
    print("  Bazel: %s" % arguments.bazel)
    print("  copied workspace: %s" % arguments.workspace)
    verify_cycle(arguments.analyzer, arguments.bazel, arguments.workspace, reports)
    verify_unused_tests_and_exclude(arguments.analyzer, arguments.bazel, arguments.workspace, reports)
    verify_build_time(arguments.analyzer, arguments.bazel, arguments.workspace, reports)
    verify_web_flow(arguments.analyzer, arguments.bazel, arguments.workspace, reports)
    print("PASS: real Bazel CLI and Web API integration scenarios")


if __name__ == "__main__":
    try:
        main()
    except AssertionError as error:
        print("FAIL: %s" % error, file=sys.stderr)
        sys.exit(1)
