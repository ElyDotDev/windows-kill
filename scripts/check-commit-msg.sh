#!/usr/bin/env bash
# Checks a commit message file: the title follows Conventional Commits (type(scope)!: summary) and is at
# most 100 characters, not counting the " (#123)" that GitHub adds to a squash merge's title. The commit-msg
# hook (git config core.hooksPath .githooks) and CI run it.
title=$(grep -v '^#' "$1" | head -n 1)
case "$title" in "Merge "*) exit 0 ;; esac
types='feat|fix|docs|test|ci|build|chore|refactor|perf|style|revert'
if ! grep -Eq "^($types)(\([a-z0-9._/-]+\))?!?: [^ ]" <<<"$title"; then
    echo "Not a Conventional Commits title, such as 'fix(python): end the wait on Ctrl+C': $title" >&2
    exit 1
fi
title=$(sed -E 's/ \(#[0-9]+\)$//' <<<"$title")
if [[ "${#title}" -gt 100 ]]; then
    echo "The title is ${#title} characters; keep it to 100: $title" >&2
    exit 1
fi
