"""Sends Ctrl+C to the PID given, by the helper alone, and waits up to 5 s for it to exit, with the package from the
folder given. Usage: python probe.py <folder holding windows_kill> <pid>
Exits with 0 only if the helper delivered it and the process exited."""

import sys

sys.path.insert(0, sys.argv[1])
import windows_kill

r = windows_kill.kill(int(sys.argv[2]), "SIGINT", methods=["helper"], wait=5, reject=False)
print(f"status={r.status} method={r.method} exited={r.exited} from={windows_kill.__file__!a}")
sys.exit(0 if r.method == "helper" and r.exited else 1)
