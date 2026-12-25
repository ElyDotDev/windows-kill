#!/usr/bin/env bash
# The "Changed files" job of .github/workflows/ci.yml: prints which of its jobs a pull request needs, as job outputs.
# HEAD is the pull request merged into its base (or $1, to try another commit).
set -euo pipefail

docs='^(docs|\.claude|\.github/ISSUE_TEMPLATE)/|\.md$'
ci='^scripts/ci-changes\.sh$|^\.github/workflows/ci\.yml$'
# What the recipes build or install: a new source file changes CMakeLists.txt.
packaging='^(packaging|cmake|include|resources)/|^CMakeLists\.txt$|^scripts/make-packages\.ps1$'

full=true code=true recipes=true node=true
if [[ "${GITHUB_EVENT_NAME:-}" == pull_request ]]; then
    full=false
    # --no-renames: a renamed file counts by its old name too.
    all=$(git diff --name-only --no-renames "${1:-HEAD}^1" "${1:-HEAD}")
    echo "$all" >&2
    files=$(grep -Ev "$docs" <<<"$all" || true)
    [[ -n "$files" ]] || code=false
    grep -Eq "$packaging|$ci" <<<"$files" || recipes=false
    grep -Eq "^bindings/node/|$ci" <<<"$files" || node=false
fi
echo "full=$full"
echo "code=$code"
echo "packaging=$recipes"
echo "node=$node"
