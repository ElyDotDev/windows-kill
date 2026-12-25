#!/usr/bin/env python3
"""The "CI result" job of .github/workflows/ci.yml, the one check of that workflow a merge needs. It fails if a job
failed or was cancelled, and if a job is missing from its `needs`, since that job's failure would go unseen.

NEEDS is the job's `needs` context as JSON. A skipped job is fine if a job it needs was skipped or failed, since that
one is in the list too, or if its own `if:` left it out. GitHub takes a misspelled name in an `if:` as empty, and the
job would be skipped each time. So an `if:` on another job's output has one form only, and each output is "true" or
"false"."""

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

for job, output in sorted(set(re.findall(r"needs\.([\w-]+)\.outputs\.([\w-]+)", text))):
    value = needs.get(job, {}).get("outputs", {}).get(output)
    if value not in ("true", "false"):
        problems.append(f"needs.{job}.outputs.{output} is {value!r}, neither 'true' nor 'false'")
for name, block in jobs.items():
    condition = re.search(r"^    if: (.*(?:\n      .*)*)", block, re.MULTILINE)
    if condition and "needs" in condition[1]:
        output = re.fullmatch(r"needs\.changes\.outputs\.(\w+) == 'true'", condition[1])
        if not output:
            problems.append(f"{name}: its `if: {condition[1]}` isn't `needs.changes.outputs.<name> == 'true'`")
        elif results.get(name) == "skipped" and needs["changes"]["outputs"].get(output[1]) == "true":
            problems.append(f"{name}: skipped, but needs.changes.outputs.{output[1]} is 'true'")

for name, result in results.items():
    print(f"{name}: {result}")
if problems:
    sys.exit("\nCI failed:\n" + "\n".join(problems))
