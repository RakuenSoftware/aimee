#!/bin/sh
# A parallel test may recreate its HOME. Give each binary its own HOME/TMPDIR
# so that cannot remove another test's repositories, sockets, or configuration.
# Also bound each individual binary with `timeout` when available so a single
# hung test fails fast with its buffered output instead of burning a 45m CI job.
set -u
case_home=$(mktemp -d /tmp/aut.XXXXXX) || exit 1
trap 'rm -rf "$case_home"' EXIT HUP INT TERM
timeout_secs="${AIMEE_UNIT_TEST_TIMEOUT_SECS:-300}"
if [ "$timeout_secs" -gt 0 ] 2>/dev/null && command -v timeout >/dev/null 2>&1; then
  t0=$(date +%s)
  timeout --kill-after=10 "$timeout_secs" \
    env HOME="$case_home" TMPDIR="$case_home" AIMEE_CONFIG_TEST_HOST_HOME="$case_home" "$@"
  rc=$?
  if [ "$rc" -eq 124 ] || { [ "$rc" -eq 137 ] && [ "$(($(date +%s) - t0))" -ge "$timeout_secs" ]; }; then
    echo "aimee: unit test timed out after ${timeout_secs}s: $*" >&2
  fi
  exit "$rc"
fi
env HOME="$case_home" TMPDIR="$case_home" AIMEE_CONFIG_TEST_HOST_HOME="$case_home" "$@"
