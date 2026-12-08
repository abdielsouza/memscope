#!/usr/bin/env python3

import os
import pathlib
import subprocess
import sys
import time


def has_live_group_members(group_id):
    result = subprocess.run(
        ["ps", "-axo", "pgid=,stat="],
        check=True,
        capture_output=True,
        text=True,
    )
    for line in result.stdout.splitlines():
        fields = line.split()
        if len(fields) >= 2 and fields[0].isdigit():
            if int(fields[0]) == group_id and not fields[1].startswith("Z"):
                return True
    return False


def main():
    if len(sys.argv) != 2:
        raise SystemExit("usage: gui_guardian_test.py <memscope_gui>")

    gui = str(pathlib.Path(sys.argv[1]).resolve())
    helper = """
import os
import subprocess
import sys
import time

environment = os.environ.copy()
environment["MEMSCOPE_GUARDIAN_PRELOAD"] = ""
environment["MEMSCOPE_GUARDIAN_SHM_NAME"] = "/memscope_guardian_test"
guardian = subprocess.Popen(
    [
        sys.argv[1],
        "--memscope-guardian",
        str(os.getpid()),
        "/bin/sh",
        "-c",
        "sleep 30 & wait",
    ],
    env=environment,
    stdin=subprocess.DEVNULL,
    stdout=subprocess.DEVNULL,
    stderr=subprocess.DEVNULL,
    start_new_session=True,
)
print(guardian.pid, flush=True)
time.sleep(0.2)
os._exit(0)
"""
    parent = subprocess.run(
        [sys.executable, "-c", helper, gui],
        check=True,
        capture_output=True,
        text=True,
        timeout=5,
    )
    guardian_group = int(parent.stdout.strip())

    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        if not has_live_group_members(guardian_group):
            print("GUI guardian abrupt-exit test passed")
            return
        time.sleep(0.05)

    raise AssertionError("guardian left target processes running after parent exit")


if __name__ == "__main__":
    main()
