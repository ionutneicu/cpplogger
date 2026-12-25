#!/usr/bin/env bash
# Runs a command that must fail and point the user at the cpp-11 branch.
set -uo pipefail

if output=$("$@" 2>&1); then
    printf '%s\n' "$output"
    echo "error: expected this to fail: $*" >&2
    exit 1
fi
printf '%s\n' "$output"
if ! grep -q 'git checkout cpp-11' <<<"$output"; then
    echo "error: it failed, but without the hint to use the cpp-11 branch" >&2
    exit 1
fi
