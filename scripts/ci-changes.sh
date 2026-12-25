#!/usr/bin/env bash
# The "Changed files" job of .github/workflows/ci.yml: prints which of its jobs a pull request needs, as job outputs.
# HEAD is the pull request merged into its base (or $1, to try another commit). When in doubt, true.
set -euo pipefail

docs='^(docs|\.claude|\.github/ISSUE_TEMPLATE)/|\.md$'
# What the recipes build or install: a new source file changes CMakeLists.txt.
packaging='^(packaging|cmake|include|resources)/|^CMakeLists\.txt$|^scripts/make-packages\.ps1$|^(scripts/ci-changes\.sh|\.github/workflows/ci\.yml)$'

code=true recipes=true
if [[ "${GITHUB_EVENT_NAME:-}" == pull_request ]]; then
    # --no-renames: a renamed file counts by its old name too.
    files=$(git diff --name-only --no-renames "${1:-HEAD}^1" "${1:-HEAD}")
    echo "$files" >&2
    grep -Evq "$docs" <<<"$files" || code=false
    grep -Eq "$packaging" <<<"$files" || recipes=false
fi
echo "code=$code"
echo "packaging=$recipes"
