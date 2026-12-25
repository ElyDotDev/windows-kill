#!/usr/bin/env bash
# The "Changed files" job of .github/workflows/ci.yml: prints which of its jobs a pull request needs, as job outputs.
# HEAD is the pull request merged into its base (or $1, to try another commit). When in doubt, true.
set -euo pipefail

# Lines of `git diff --name-status`. Only a new or changed text counts as docs: the packages ship their README, so
# one that is gone (or renamed: --no-renames shows it as gone) can break a build.
docs='^[AM]\s+((docs|\.claude|\.github/ISSUE_TEMPLATE)/|.*\.md$)'
# What the recipes build or install: a new source file changes CMakeLists.txt.
packaging='^.\s+((packaging|cmake|include|resources)/|(CMakeLists\.txt|scripts/make-packages\.ps1|scripts/ci-changes\.sh|\.github/workflows/ci\.yml)$)'

# grep, but a pattern it can't read ends the script: the job fails, and with it CI, and no test is skipped.
matches() {
    local status=0
    grep -Eq "$@" || status=$?
    [[ $status -lt 2 ]] || exit 2
    return $status
}

outputs() {
    local files code=true recipes=true
    files=$(cat)
    matches -v "$docs" <<<"$files" || code=false
    matches "$packaging" <<<"$files" || recipes=false
    echo "code=$code packaging=$recipes"
}

# Its own test, on every run: what each change must run.
expect() {
    local got
    got=$(outputs <<<"$1")
    [[ $got == "$2" ]] || { echo "ci-changes.sh is wrong about '$1': $got, not $2" >&2; exit 1; }
}
for file in src/core/api.cpp cli/windows_kill_cli.cpp tests/vectors/scenarios.json bindings/go/go.mod scripts/check.sh \
    .github/workflows/release.yml a-new-folder/file notes.md.txt; do
    expect $'M\t'"$file" "code=true packaging=false"
done
for file in CMakeLists.txt include/windows_kill.h packaging/conan/conanfile.py .github/workflows/ci.yml scripts/ci-changes.sh; do
    expect $'M\t'"$file" "code=true packaging=true"
done
expect $'M\tREADME.md\nM\tdocs/recipes.md\nA\tbindings/go/README.md' "code=false packaging=false"
expect $'M\tREADME.md\nM\tsrc/core/api.cpp' "code=true packaging=false"
expect $'D\tbindings/rust/README.md' "code=true packaging=false"
expect "" "code=true packaging=false"

result="code=true packaging=true"
if [[ "${GITHUB_EVENT_NAME:-}" == pull_request ]]; then
    files=$(git diff --name-status --no-renames "${1:-HEAD}^1" "${1:-HEAD}")
    echo "$files" >&2
    result=$(outputs <<<"$files")
fi
tr ' ' '\n' <<<"$result"
