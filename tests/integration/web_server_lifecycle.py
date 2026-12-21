#!/usr/bin/env python3
"""Exercise real WebServer startup, request teardown, task drain, and SIGTERM."""

import argparse
import json
import os
from pathlib import Path
import signal
import socket
import subprocess
import sys
import tempfile
import time

from integration_helpers import (
    free_loopback_port,
    http_json,
    kill_process_group,
    log_excerpt,
    wait_for_health,
)


STALLED_SHUTDOWN_DEADLINE = 5.0
ANALYSIS_SHUTDOWN_DEADLINE = 15.0
TERMINAL_STATUSES = {"completed", "failed", "cancelled", "canceled"}


def server_environment(root, workspace, fake_bazel, delay):
    temp_dir = root / "tmp"
    home_dir = root / "home"
    temp_dir.mkdir(parents=True, exist_ok=True)
    home_dir.mkdir(parents=True, exist_ok=True)
    environment = os.environ.copy()
    environment.update(
        {
            "HOME": str(home_dir),
            "TMPDIR": str(temp_dir),
            "FAKE_BAZEL_DELAY_SECONDS": str(delay),
            "FAKE_BAZEL_LOG": str(root / "fake-bazel.jsonl"),
        }
    )
    return environment


def start_server(analyzer, workspace, fake_bazel, root, delay):
    root.mkdir(parents=True, exist_ok=True)
    port = free_loopback_port()
    log_path = root / "server.log"
    log_handle = open(log_path, "w", encoding="utf-8")
    command = [
        str(analyzer),
        "--ui",
        "--port",
        str(port),
        "--workspace",
        str(workspace),
        "--bazel_path",
        str(fake_bazel),
        "--retry-count",
        "0",
        "--log-level",
        "INFO",
    ]
    try:
        process = subprocess.Popen(
            command,
            stdin=subprocess.DEVNULL,
            stdout=log_handle,
            stderr=subprocess.STDOUT,
            env=server_environment(root, workspace, fake_bazel, delay),
            start_new_session=True,
        )
    except Exception:
        log_handle.close()
        raise
    return process, log_handle, log_path, port


def stop_with_sigterm(process, deadline, description, log_path):
    started = time.monotonic()
    process.send_signal(signal.SIGTERM)
    try:
        return_code = process.wait(timeout=deadline)
    except subprocess.TimeoutExpired:
        raise AssertionError(
            "%s did not exit within %.1fs after SIGTERM; server log:\n%s"
            % (description, deadline, log_excerpt(log_path))
        )
    elapsed = time.monotonic() - started
    if return_code != 0:
        raise AssertionError(
            "%s exited with code %s after SIGTERM (expected 0); server log:\n%s"
            % (description, return_code, log_excerpt(log_path))
        )
    return elapsed


def wait_for_stalled_request(port, process, timeout=3.0):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if process.poll() is not None:
            raise AssertionError("server exited while incomplete client was connected")
        status = http_json(port, "GET", "/api/status", timeout=1.0)
        if status.get("active_requests", 0) >= 1:
            return
        time.sleep(0.03)
    raise AssertionError("server never registered the incomplete HTTP request as active")


def exercise_incomplete_request(analyzer, workspace, fake_bazel, root):
    process, log_handle, log_path, port = start_server(
        analyzer, workspace, fake_bazel, root, delay=0.0
    )
    try:
        wait_for_health(port, process)
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as stalled:
            stalled.settimeout(2.0)
            stalled.connect(("127.0.0.1", port))
            stalled.sendall(
                b"POST /api/analyze HTTP/1.1\r\n"
                b"Host: 127.0.0.1\r\n"
                b"Content-Length: 1000\r\n\r\n"
                b"{\"incomplete\":"
            )
            wait_for_stalled_request(port, process)
            elapsed = stop_with_sigterm(
                process,
                STALLED_SHUTDOWN_DEADLINE,
                "server with an incomplete HTTP client",
                log_path,
            )
        print("    incomplete client: clean SIGTERM exit in %.3fs" % elapsed)
    except AssertionError as error:
        raise AssertionError("%s\nserver log:\n%s" % (error, log_excerpt(log_path)))
    finally:
        kill_process_group(process)
        log_handle.close()


def submit_cycle_task(port, workspace, fake_bazel, target_scope):
    response = http_json(
        port,
        "POST",
        "/api/analyze",
        payload={
            "mode": "cycle",
            "workspace_path": str(workspace),
            "bazel_binary": str(fake_bazel),
            "target_scope": target_scope,
            "include_tests": False,
            "force_refresh": True,
        },
    )
    if not response.get("task_id"):
        raise AssertionError("analysis submission did not return task_id: %r" % response)
    return response["task_id"]


def wait_until_running(port, process, task_ids, timeout=5.0):
    deadline = time.monotonic() + timeout
    latest = {}
    while time.monotonic() < deadline:
        if process.poll() is not None:
            raise AssertionError("server exited before an analysis entered running state")
        for task_id in task_ids:
            latest[task_id] = http_json(port, "GET", "/api/tasks/" + task_id, timeout=1.0)
        running = {
            task_id for task_id, payload in latest.items() if payload.get("status") == "running"
        }
        if running:
            queued = {
                task_id for task_id, payload in latest.items() if payload.get("status") == "queued"
            }
            return running, queued
        time.sleep(0.02)
    raise AssertionError("no analysis entered running state within %.1fs: %r" % (timeout, latest))


def read_final_tasks(root, task_ids):
    history_path = root / "tmp" / "bazel-deps-checker-ui-tasks.json"
    try:
        with open(history_path, "r", encoding="utf-8") as stream:
            history = json.load(stream)
    except (OSError, json.JSONDecodeError) as error:
        raise AssertionError("cannot read persisted task history %s: %s" % (history_path, error))
    by_id = {item.get("task_id"): item for item in history if isinstance(item, dict)}
    missing = set(task_ids) - set(by_id)
    if missing:
        raise AssertionError("persisted task history is missing tasks %s" % sorted(missing))
    return by_id


def exercise_analysis_shutdown(analyzer, workspace, fake_bazel, root, delay):
    process, log_handle, log_path, port = start_server(
        analyzer, workspace, fake_bazel, root, delay=delay
    )
    try:
        wait_for_health(port, process)
        task_ids = [
            submit_cycle_task(port, workspace, fake_bazel, scope)
            for scope in ("//:a", "//:b", "//...")
        ]
        running, queued = wait_until_running(port, process, task_ids)
        print(
            "    SIGTERM with running=%s queued=%s"
            % (sorted(running), sorted(queued))
        )
        elapsed = stop_with_sigterm(
            process,
            ANALYSIS_SHUTDOWN_DEADLINE,
            "server with running/queued analyses",
            log_path,
        )

        final_tasks = read_final_tasks(root, task_ids)
        final_statuses = {task_id: final_tasks[task_id].get("status") for task_id in task_ids}
        stuck = {
            task_id: status
            for task_id, status in final_statuses.items()
            if status not in TERMINAL_STATUSES
        }
        if stuck:
            raise AssertionError("tasks remained non-terminal after shutdown: %r" % stuck)
        interrupted = {
            task_id: final_statuses[task_id]
            for task_id in running
            if final_statuses[task_id] != "completed"
        }
        if interrupted:
            raise AssertionError(
                "tasks already running at SIGTERM did not finish naturally: %r" % interrupted
            )
        print(
            "    analysis drain: clean exit in %.3fs; final statuses=%s"
            % (elapsed, final_statuses)
        )
    except AssertionError as error:
        raise AssertionError("%s\nserver log:\n%s" % (error, log_excerpt(log_path)))
    finally:
        kill_process_group(process)
        log_handle.close()


def create_workspace(path):
    path.mkdir(parents=True)
    (path / "WORKSPACE").write_text('workspace(name = "lifecycle_fake")\n', encoding="utf-8")
    (path / "BUILD").write_text(
        """cc_library(
    name = "a",
    hdrs = ["a.h"],
    deps = [":b"],
)

cc_library(
    name = "b",
    hdrs = ["b.h"],
    deps = [":a"],
)
""",
        encoding="utf-8",
    )
    (path / "a.h").write_text("#pragma once\n", encoding="utf-8")
    (path / "b.h").write_text("#pragma once\n", encoding="utf-8")
    (path / "a.cc").write_text('#include "a.h"\n', encoding="utf-8")
    (path / "b.cc").write_text('#include "b.h"\n', encoding="utf-8")


def parse_arguments():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "analyzer",
        nargs="?",
        default=os.environ.get("ANALYZER_BINARY") or os.environ.get("BAZEL_DEPS_ANALYZER"),
        help="analyzer binary path (or ANALYZER_BINARY/BAZEL_DEPS_ANALYZER)",
    )
    parser.add_argument(
        "--rounds",
        type=int,
        default=int(os.environ.get("LIFECYCLE_ROUNDS", "3")),
        help="number of complete start/stop rounds (default: 3)",
    )
    parser.add_argument(
        "--fake-delay",
        type=float,
        default=float(os.environ.get("FAKE_BAZEL_DELAY_SECONDS", "0.25")),
        help="delay per fake Bazel invocation (default: 0.25s)",
    )
    arguments = parser.parse_args()
    if not arguments.analyzer:
        parser.error("provide the analyzer path as argv[1] or ANALYZER_BINARY")
    if arguments.rounds < 1:
        parser.error("--rounds must be at least 1")
    if arguments.fake_delay < 0:
        parser.error("--fake-delay cannot be negative")
    arguments.analyzer = Path(arguments.analyzer).expanduser().resolve()
    if not arguments.analyzer.is_file() or not os.access(str(arguments.analyzer), os.X_OK):
        parser.error("analyzer is not an executable file: %s" % arguments.analyzer)
    return arguments


def main():
    arguments = parse_arguments()
    fake_bazel = Path(__file__).resolve().with_name("fake_bazel.py")
    if not os.access(str(fake_bazel), os.X_OK):
        raise AssertionError("fake Bazel is not executable: %s" % fake_bazel)

    print("WebServer lifecycle integration")
    print("  analyzer: %s" % arguments.analyzer)
    print("  rounds: %d" % arguments.rounds)
    with tempfile.TemporaryDirectory(prefix="bazel-deps-lifecycle-") as temporary:
        root = Path(temporary)
        for round_number in range(1, arguments.rounds + 1):
            print("  round %d/%d" % (round_number, arguments.rounds))
            round_root = root / ("round-%d" % round_number)
            workspace = round_root / "workspace"
            create_workspace(workspace)
            exercise_incomplete_request(
                arguments.analyzer, workspace, fake_bazel, round_root / "stalled"
            )
            exercise_analysis_shutdown(
                arguments.analyzer,
                workspace,
                fake_bazel,
                round_root / "analysis",
                arguments.fake_delay,
            )
    print("PASS: all WebServer lifecycle rounds completed cleanly")


if __name__ == "__main__":
    try:
        main()
    except AssertionError as error:
        print("FAIL: %s" % error, file=sys.stderr)
        sys.exit(1)
