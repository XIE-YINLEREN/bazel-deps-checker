#!/usr/bin/env python3
"""Small stdlib-only helpers shared by the integration scenarios."""

import http.client
import json
import os
import signal
import socket
import subprocess
import time


def free_loopback_port():
    """Reserve then release an ephemeral loopback port for the next server."""
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def http_json(port, method, path, payload=None, timeout=5.0):
    """Make one local API call and return its decoded JSON body."""
    connection = http.client.HTTPConnection("127.0.0.1", port, timeout=timeout)
    try:
        body = None
        headers = {}
        if payload is not None:
            body = json.dumps(payload).encode("utf-8")
            headers["Content-Type"] = "application/json"
        connection.request(method, path, body=body, headers=headers)
        response = connection.getresponse()
        raw = response.read()
        if response.status < 200 or response.status >= 300:
            raise AssertionError(
                "%s %s returned HTTP %d: %s"
                % (method, path, response.status, raw.decode("utf-8", "replace"))
            )
        if not raw:
            return None
        try:
            return json.loads(raw.decode("utf-8"))
        except (UnicodeDecodeError, json.JSONDecodeError) as error:
            raise AssertionError(
                "%s %s returned invalid JSON: %s; body=%r" % (method, path, error, raw)
            )
    finally:
        connection.close()


def wait_for_health(port, process, timeout=20.0):
    """Wait until the real server accepts requests and reports healthy."""
    deadline = time.monotonic() + timeout
    last_error = None
    while time.monotonic() < deadline:
        if process.poll() is not None:
            raise AssertionError("server exited before health check with code %s" % process.returncode)
        try:
            payload = http_json(port, "GET", "/api/health", timeout=1.0)
            if payload.get("ok") is True:
                return payload
            last_error = AssertionError("health response did not contain ok=true: %r" % payload)
        except (OSError, http.client.HTTPException, AssertionError) as error:
            last_error = error
        time.sleep(0.05)
    raise AssertionError("health endpoint was not ready within %.1fs: %s" % (timeout, last_error))


def kill_process_group(process):
    """Best-effort cleanup for an analyzer and its shell/Bazel descendants."""
    if process.poll() is None:
        try:
            os.killpg(process.pid, signal.SIGTERM)
        except ProcessLookupError:
            pass
        try:
            process.wait(timeout=0.5)
        except subprocess.TimeoutExpired:
            try:
                os.killpg(process.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            process.wait(timeout=2.0)


def log_excerpt(path, limit=12000):
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as stream:
            text = stream.read()
    except OSError as error:
        return "<unable to read log %s: %s>" % (path, error)
    return text[-limit:]


def unused_dependency_pairs(document):
    """Flatten OutputReport's unused-dependency JSON into (from, to) pairs."""
    try:
        groups = document["unused_dependencies_report"]["grouped_dependencies"]
    except (KeyError, TypeError) as error:
        raise AssertionError("missing unused_dependencies_report/grouped_dependencies: %s" % error)
    pairs = set()
    for group in groups:
        from_target = group.get("from_target")
        for dependency in group.get("dependencies", []):
            pairs.add((from_target, dependency.get("to_target")))
    return pairs


def require_pair(document, expected, present=True):
    pairs = unused_dependency_pairs(document)
    actually_present = expected in pairs
    if actually_present != present:
        expectation = "present" if present else "absent"
        raise AssertionError(
            "expected dependency %s -> %s to be %s; actual pairs: %s"
            % (expected[0], expected[1], expectation, sorted(pairs))
        )
