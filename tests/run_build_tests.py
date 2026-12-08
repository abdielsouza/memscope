#!/usr/bin/env python3

import pathlib
import subprocess
import sys


def target_path(name):
    root = pathlib.Path("build")
    matches = [
        path
        for path in root.rglob(name)
        if path.is_file() and ".deps" not in path.parts and ".objs" not in path.parts
    ]
    if not matches:
        raise FileNotFoundError(f"built target not found: {name}")
    matches.sort(key=lambda path: ("release" not in path.parts, str(path)))
    return matches[0].resolve()


def run(command):
    subprocess.run(command, check=True)


def main():
    if len(sys.argv) != 1:
        raise SystemExit("usage: run_build_tests.py")

    tracker_tests = target_path("memscope_tracker_tests")
    cli = target_path("memscope")
    gui = target_path("memscope_gui")
    hook = target_path("libmemscope_hook.dylib" if sys.platform == "darwin" else "libmemscope_hook.so")
    target = target_path("memscope_test_target")
    preload = target_path(
        "libmemscope_test_preload.dylib"
        if sys.platform == "darwin"
        else "libmemscope_test_preload.so"
    )
    live_tests = target_path("memscope_live_snapshot_tests")

    run([str(tracker_tests)])
    run([sys.executable, "tests/gui_guardian_test.py", str(gui)])
    run(
        [
            sys.executable,
            "tests/run_cli_tests.py",
            str(cli),
            str(hook),
            str(target),
            str(preload),
        ]
    )
    run([str(live_tests), str(hook), str(target)])


if __name__ == "__main__":
    main()
