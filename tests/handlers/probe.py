"""Python probe. Usage: python probe.py default|handlers"""

import atexit
import os
import signal
import sys
import time

LOG = os.environ["PROBE_LOG"]


def log(text):
    with open(LOG, "a") as f:
        f.write(text + "\n")


def on(name):
    def handler(*_):
        log(name + " handler")
        sys.exit(0)

    return handler


atexit.register(log, "atexit")
if sys.argv[1] == "handlers":
    signal.signal(signal.SIGINT, on("SIGINT"))
    signal.signal(signal.SIGBREAK, on("SIGBREAK"))
    signal.signal(signal.SIGTERM, on("SIGTERM"))
open(LOG + ".ready", "w").close()
try:
    time.sleep(15)
    log("slept to the end")
except KeyboardInterrupt:
    log("KeyboardInterrupt")
