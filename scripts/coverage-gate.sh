#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Fail when test coverage drops below the project's minimums.
#
# Usage: scripts/coverage-gate.sh <tracefile> <min-lines> <min-branches>
#
# The tracefile is the one `make lcov` writes (docs/coverage/.lcov.total):
# src/ only, generated code removed, branches counted without the edges
# GCC adds for exceptions. lcov 2.0 can fail on line coverage by itself
# but not on branch coverage, so both are read from its summary here.

set -euo pipefail

if [ "$#" -ne 3 ]; then
  echo "usage: $0 <tracefile> <min-lines> <min-branches>" >&2
  exit 2
fi
trace=$1
min_lines=$2
min_branches=$3

summary=$(lcov --summary "$trace" --rc branch_coverage=1 \
  --ignore-errors inconsistent,corrupt 2>&1)

percent() {
  # "  lines.......: 95.9% (11602 of 12102 lines)" -> 95.9
  printf '%s\n' "$summary" | awk -v what="$1" \
    '$1 ~ "^"what"\\." { sub(/%/, "", $2); print $2; exit }'
}

lines=$(percent lines)
branches=$(percent branches)
if [ -z "$lines" ] || [ -z "$branches" ]; then
  echo "coverage-gate: no line or branch figures in the lcov summary:" >&2
  printf '%s\n' "$summary" >&2
  exit 1
fi

status=0
check() {
  # $1 name, $2 measured, $3 minimum
  if awk -v m="$2" -v n="$3" 'BEGIN { exit !(m + 0 < n + 0) }'; then
    echo "coverage-gate: $1 coverage $2% is below the minimum of $3%" >&2
    status=1
  else
    echo "coverage-gate: $1 coverage $2% (minimum $3%)"
  fi
}
check lines "$lines" "$min_lines"
check branch "$branches" "$min_branches"
exit "$status"
