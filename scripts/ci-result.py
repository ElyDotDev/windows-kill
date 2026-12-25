#!/usr/bin/env python3
"""The "CI result" job of .github/workflows/ci.yml, the one check of that workflow a merge needs. It fails if a job
failed or was cancelled, and if a job is missing from its `needs`, since that job's failure would go unseen.

NEEDS is the job's `needs` context as JSON. A skipped job is fine: its own `if:` left it out, or a job it needs
failed, and that one is in the list too."""

import json
import os
import re
import sys
from pathlib import Path

workflow = Path(__file__).resolve().parent.parent / ".github/workflows/ci.yml"
jobs = re.findall(r"^  ([^\s#:]+):", workflow.read_text(encoding="utf-8").split("\njobs:\n", 1)[1], re.MULTILINE)
results = {name: job["result"] for name, job in json.loads(os.environ["NEEDS"]).items()}

problems = [f"{name}: {result}" for name, result in results.items() if result not in ("success", "skipped")]
problems += [f"{name}: not in the needs of the result job" for name in jobs if name not in results and name != "result"]

for name, result in results.items():
    print(f"{name}: {result}")
if problems:
    sys.exit("\nCI failed:\n" + "\n".join(problems))
