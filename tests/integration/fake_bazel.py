#!/usr/bin/env python3
"""Deterministic local Bazel substitute for WebServer lifecycle tests.

Environment controls:
  FAKE_BAZEL_DELAY_SECONDS  Delay each invocation (float, default 0).
  FAKE_BAZEL_LOG            Optional JSON-lines invocation log.
"""

import json
import os
import sys
import time


def log_event(event, arguments, started):
    path = os.environ.get("FAKE_BAZEL_LOG")
    if not path:
        return
    record = {
        "event": event,
        "pid": os.getpid(),
        "arguments": arguments,
        "time": started,
        "monotonic": time.monotonic(),
    }
    data = (json.dumps(record, sort_keys=True) + "\n").encode("utf-8")
    descriptor = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_APPEND, 0o600)
    try:
        os.write(descriptor, data)
    finally:
        os.close(descriptor)


def main():
    arguments = sys.argv[1:]
    started = time.time()
    log_event("start", arguments, started)
    delay = float(os.environ.get("FAKE_BAZEL_DELAY_SECONDS", "0"))
    if delay > 0:
        time.sleep(delay)

    if arguments and arguments[0] == "version":
        print("Build label: fake-bazel-lifecycle")
    elif arguments and arguments[0] == "query":
        # Comprehensive discovery only accepts rules. The per-target unified
        # query also needs source/header labels to populate BazelTarget.
        query_expression = arguments[1] if len(arguments) > 1 else ""
        print("cc_library rule //:a")
        print("cc_library rule //:b")
        if "union labels" in query_expression:
            print("source file //:a.cc")
            print("source file //:a.h")
            print("source file //:b.cc")
            print("source file //:b.h")
    elif arguments and arguments[0] == "build":
        # Not used by the lifecycle scenario, but fail clearly if it is ever
        # accidentally selected instead of silently pretending to build.
        print("fake Bazel does not implement build", file=sys.stderr)
        log_event("end", arguments, started)
        return 2

    log_event("end", arguments, started)
    return 0


if __name__ == "__main__":
    sys.exit(main())
