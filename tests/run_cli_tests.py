#!/usr/bin/env python3

import json
import os
import subprocess
import sys


def run(command, environment=None):
    return subprocess.run(
        command,
        check=False,
        capture_output=True,
        text=True,
        env=environment,
    )


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def main():
    if len(sys.argv) != 5:
        raise SystemExit(
            "usage: run_cli_tests.py <memscope> <hook.so> "
            "<integration-target> <preload-marker.so>"
        )

    cli, hook, target, marker = map(os.path.abspath, sys.argv[1:])
    preload_variable = (
        "DYLD_INSERT_LIBRARIES" if sys.platform == "darwin" else "LD_PRELOAD"
    )
    for path in (cli, hook, target, marker):
        require(os.path.isfile(path), f"test input does not exist: {path}")

    result = run([cli, "run", "--json", target, "noisy"])
    require(result.returncode == 0, f"normal run failed: {result.stderr}")
    require(
        "target output belongs on stderr" in result.stderr,
        "target stdout was not separated from the JSON report",
    )

    report = json.loads(result.stdout)
    require(report["schema_version"] == 1, "unexpected JSON schema version")
    require(report["tool"] == "MemScope", "missing report tool name")
    require(report["version"], "missing report version")
    require(report["process"]["exit_code"] == 0, "wrong target exit code")
    require(
        {"total", "frees", "reallocations", "active", "dropped", "unknown_frees"}
        <= report["allocations"].keys(),
        "allocation schema is incomplete",
    )
    require(
        {"current_bytes", "peak_bytes"} <= report["memory"].keys(),
        "memory schema is incomplete",
    )

    text_result = run([cli, "run", target])
    require(text_result.returncode == 0, "text report run failed")
    require("MEMORY ALLOCATION SUMMARY" in text_result.stdout, "text report missing")
    require("Process exit code: 0" in text_result.stdout, "text status missing")

    nonzero = run([cli, "run", "--json", target, "exit"])
    require(nonzero.returncode == 23, "CLI did not propagate a nonzero exit code")
    nonzero_report = json.loads(nonzero.stdout)
    require(
        nonzero_report["process"]["exit_code"] == 23,
        "JSON report has the wrong process status",
    )

    signaled = run([cli, "run", "--json", target, "signal"])
    require(signaled.returncode == 128 + 15, "CLI did not report SIGTERM status")
    require(not signaled.stdout, "signal termination unexpectedly produced a report")
    require(
        "unable to retrieve process statistics" in signaled.stderr,
        "signal termination was not diagnosed",
    )

    missing = run([cli, "run", "--json", target + ".does-not-exist"])
    require(missing.returncode == 127, "exec failure status was not propagated")
    require("exec failed" in missing.stderr, "exec failure was not diagnosed")

    environment = os.environ.copy()
    environment[preload_variable] = marker
    preserved = run([cli, "run", "--json", target, "preload"], environment)
    require(
        preserved.returncode == 0,
        f"existing {preload_variable} was not preserved: {preserved.stderr}",
    )
    preserved_report = json.loads(preserved.stdout)
    require(preserved_report["process"]["exit_code"] == 0, "preload report invalid")

    print("CLI integration tests passed")


if __name__ == "__main__":
    main()
