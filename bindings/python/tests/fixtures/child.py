"""A test process: child.py <signals> <depth> <log>

Logs "<pid> <signal>" for each listed signal it gets, then exits. Each process writes a file of its own,
<log>.<pid>: on Windows, append mode is a seek and a write, and two processes appending to one file at
once can overwrite each other's line. With depth > 0 it starts a copy
of itself (depth - 1) first. It prints "ready <pid>" for each process in its chain, deepest first, once all
of them have their handlers in place. Standard library only: it runs on the base interpreter.
"""

from __future__ import annotations

import os
import signal
import subprocess
import sys
import time
from types import FrameType


def main() -> None:
    names = sys.argv[1] if len(sys.argv) > 1 else "SIGINT"
    depth = int(sys.argv[2]) if len(sys.argv) > 2 else 0
    log = sys.argv[3] if len(sys.argv) > 3 else ""

    def handler(number: int, _frame: FrameType | None) -> None:
        if log:
            with open(f"{log}.{os.getpid()}", "a", encoding="utf-8") as file:
                file.write(f"{os.getpid()} {signal.Signals(number).name}\n")
        os._exit(0)

    for name in names.split(","):
        signal.signal(getattr(signal, name), handler)

    if depth > 0:
        child = subprocess.Popen(
            [sys.executable, __file__, names, str(depth - 1), log], stdout=subprocess.PIPE, text=True
        )
        assert child.stdout is not None
        lines = [child.stdout.readline().strip() for _ in range(depth)]
        print("\n".join([*lines, f"ready {os.getpid()}"]), flush=True)
    else:
        print(f"ready {os.getpid()}", flush=True)
        # Started where its output can't be read (in a console of its own): say so in a file instead.
        ready_file = os.environ.get("WK_READY_FILE")
        if ready_file:
            with open(ready_file, "a", encoding="utf-8") as file:
                file.write(f"ready {os.getpid()}\n")
    while True:  # keeps the process running until it is signaled
        time.sleep(1)


if __name__ == "__main__":
    main()
