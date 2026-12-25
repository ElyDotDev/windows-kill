#!/usr/bin/env python3
"""The "CI result" job of .github/workflows/ci.yml, the one check of that workflow a merge needs. It fails if a job
failed or was cancelled, and if a job is missing from its `needs`, since that job's failure would go unseen.

NEEDS is the job's `needs` context as JSON. A skipped job is fine if a job it needs was skipped or failed, since that
one is in the list too, or if its own `if:` left it out. The `changes` job's outputs decide most of those, so each
must be "true" or "false": an empty or misspelled one would skip tests, and nobody would notice."""

import json
import os
import re
import sys
from pathlib import Path

workflow = Path(__file__).resolve().parent.parent / ".github/workflows/ci.yml"
text = workflow.read_text(encoding="utf-8").split("\njobs:\n", 1)[1]
jobs = dict(re.findall(r"^  ([^\s#:]+):.*\n((?:(?:    .*)?\n)*)", text, re.MULTILINE))
needs = json.loads(os.environ["NEEDS"])
results = {name: job["result"] for name, job in needs.items()}

problems = [f"{name}: {result}" for name, result in results.items() if result not in ("success", "skipped")]
problems += [f"{name}: not in the needs of the result job" for name in jobs if name not in results and name != "result"]

OUTPUT = r"needs\.changes\.outputs\.(\w+)"
outputs = needs["changes"]["outputs"]
for output in sorted(set(re.findall(OUTPUT, text))):
    if outputs.get(output) not in ("true", "false"):
        problems.append(f"changes: its output {output!r} is {outputs.get(output)!r}, neither 'true' nor 'false'")
for name in [name for name, result in results.items() if result == "skipped"]:
    condition = re.search(r"^    if: (.*)", jobs[name], re.MULTILINE)
    for output in re.findall(OUTPUT, condition[1] if condition else ""):
        if outputs.get(output) == "true":
            problems.append(f"{name}: skipped, but the changes job's output {output!r} is 'true'")

for name, result in results.items():
    print(f"{name}: {result}")
if problems:
    sys.exit("\nCI failed:\n" + "\n".join(problems))
