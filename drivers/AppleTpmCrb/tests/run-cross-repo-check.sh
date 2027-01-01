#!/bin/sh
# SPDX-License-Identifier: MIT
# Fail-closed cross-repo TPM check for Glass, m1n1 and Mu.
#
# Runs drivers/AppleTpmCrb/tests/run-host-tests.sh with both cross-repo
# inputs explicitly set. The host script skips a cross-repo check when its
# variable is unset; this wrapper requires both inputs and fails if either
# check did not run, so a parity gap can never pass silently.
#
# Required environment:
#   M1N1_TPM_SOURCE  path to <m1n1>/src/hv_tpm.c
#   MU_ROOT          path to the Mu checkout containing
#                    Silicon/Apple/AppleSiliconPkg/Include/IndustryStandard/AuraTpmCrbAcpi.h
#
# Optional environment passed through to run-host-tests.sh:
#   CC, PYTHON
set -eu

usage() {
    cat <<'USAGE'
usage: run-cross-repo-check.sh

Required environment:
  M1N1_TPM_SOURCE  path to <m1n1>/src/hv_tpm.c
  MU_ROOT          path to the Mu checkout

Runs the AppleTpmCrb host tests, m1n1 INTF_ID/proxy parity and Mu/Glass/m1n1
TPM constants check. Exits 2 on missing/invalid inputs and 1 on test failure.
USAGE
}

if [ "${1:-}" = "--help" ] || [ "${1:-}" = "-h" ]; then
    usage
    exit 0
fi
if [ "$#" -ne 0 ]; then
    echo "TPM cross-repo: ERROR: unexpected arguments (use --help)" >&2
    exit 2
fi

if [ -z "${M1N1_TPM_SOURCE:-}" ]; then
    echo "TPM cross-repo: ERROR: M1N1_TPM_SOURCE is not set (point it to <m1n1>/src/hv_tpm.c)" >&2
    exit 2
fi
if [ ! -r "$M1N1_TPM_SOURCE" ]; then
    echo "TPM cross-repo: ERROR: M1N1_TPM_SOURCE is not readable: $M1N1_TPM_SOURCE" >&2
    exit 2
fi
if [ -z "${MU_ROOT:-}" ]; then
    echo "TPM cross-repo: ERROR: MU_ROOT is not set (point it to the Mu checkout)" >&2
    exit 2
fi
mu_header="$MU_ROOT/Silicon/Apple/AppleSiliconPkg/Include/IndustryStandard/AuraTpmCrbAcpi.h"
if [ ! -r "$mu_header" ]; then
    echo "TPM cross-repo: ERROR: Mu TPM header is not readable: $mu_header" >&2
    exit 2
fi

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
runner="$root/tests/run-host-tests.sh"
if [ ! -x "$runner" ]; then
    echo "TPM cross-repo: ERROR: host test runner is missing or not executable: $runner" >&2
    exit 2
fi

log=$(mktemp "${TMPDIR:-/tmp}/tpm-cross-repo-check.XXXXXX")
trap 'rm -f "$log"' EXIT HUP INT TERM

echo "TPM cross-repo: M1N1_TPM_SOURCE=$M1N1_TPM_SOURCE"
echo "TPM cross-repo: MU_ROOT=$MU_ROOT"

rc=0
if "$runner" >"$log" 2>&1; then
    rc=0
else
    rc=$?
fi
cat "$log"

if [ "$rc" -ne 0 ]; then
    echo "TPM cross-repo: FAIL: run-host-tests.sh exited $rc" >&2
    exit "$rc"
fi

if grep -Fq 'AppleTpmCrb: SKIP' "$log"; then
    echo "TPM cross-repo: FAIL: a required check was skipped:" >&2
    grep -F 'AppleTpmCrb: SKIP' "$log" >&2
    exit 1
fi
if ! grep -Fq 'AppleTpmCrb: parity source:' "$log"; then
    echo "TPM cross-repo: FAIL: m1n1 parity check did not run" >&2
    exit 1
fi
if ! grep -Fq 'AppleTpmCrb: cross-repo source:' "$log"; then
    echo "TPM cross-repo: FAIL: Mu TPM constants check did not run" >&2
    exit 1
fi
if ! grep -Fq 'AppleTpmCrb: host tests passed' "$log"; then
    echo "TPM cross-repo: FAIL: host test runner did not report completion" >&2
    exit 1
fi

echo "TPM cross-repo: PASS (host tests + m1n1 parity + Mu/Glass/m1n1 constants)"
