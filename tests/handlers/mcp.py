"""The Python steps of the MCP recipe in docs/recipes.md. Usage: python mcp.py <package folder> <command> [args...]"""

import os
import subprocess
import sys
import time

sys.path.insert(0, sys.argv[1])
import windows_kill

LOG = os.environ["PROBE_LOG"]


def log(text):
    with open(LOG, "a") as f:
        f.write(text + "\n")


proc = subprocess.Popen(sys.argv[2:], stdin=subprocess.PIPE)
while not os.path.exists(LOG + ".ready"):
    time.sleep(0.1)
time.sleep(0.5)
proc.stdin.close()
try:
    proc.wait(2)
except subprocess.TimeoutExpired:
    try:
        windows_kill.kill_tree(proc, "SIGINT", force_after=3, end_batch_prompt=True)
    except windows_kill.WindowsKillError as error:
        log(f"SIGINT failed: {error}")
        forced = windows_kill.kill_tree(proc, "SIGKILL", wait=5, reject=False)
        log(f"SIGKILL ok={forced.ok}")
log(f"root exited {proc.wait(5)}")
log("recipe done")
