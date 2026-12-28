#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
out=$(mktemp -d "${TMPDIR:-/tmp}/apple-tpm-crb-tests.XXXXXX")
trap 'rm -rf "$out"' EXIT HUP INT TERM

build_and_run() {
    compiler=$1
    name=$2
    shift 2

    "$compiler" -std=c11 -Wall -Wextra -Wpedantic -Wconversion -Werror \
        "$@" "$root/AppleTpmCrbCore.c" "$root/tests/AppleTpmCrbCoreTests.c" \
        -o "$out/$name"
    "$out/$name"
}

compiler=${CC:-cc}
build_and_run "$compiler" tpm-crb-core

if command -v clang >/dev/null 2>&1; then
    build_and_run clang tpm-crb-core-sanitize -fsanitize=address,undefined
fi

python=${PYTHON:-python3}
have_python=0
if command -v "$python" >/dev/null 2>&1; then
    have_python=1
    "$python" -B "$root/tests/test_tpm_host.py"
else
    echo "AppleTpmCrb: SKIP python host transport tests (no $python)"
fi

# Cross-check the C core and the host transport against the m1n1 side. The
# source is explicit: set M1N1_TPM_SOURCE to <m1n1>/src/hv_tpm.c; otherwise
# the sibling checkout at ../../../m1n1 is used. The file read, its git HEAD
# and branch are printed. A missing file is an error, not a skip.
# The source must carry INTF_ID bit 17 (m1n1 PR #76); m1n1 j873 has bit 16
# until that PR lands.
if [ -n "${M1N1_TPM_SOURCE:-}" ]; then
    m1n1_hv_tpm=$M1N1_TPM_SOURCE
else
    m1n1_hv_tpm=$root/../../../m1n1/src/hv_tpm.c
fi
if [ ! -r "$m1n1_hv_tpm" ]; then
    echo "AppleTpmCrb: ERROR: m1n1 hv_tpm.c for the parity check not found: $m1n1_hv_tpm" >&2
    echo "AppleTpmCrb: set M1N1_TPM_SOURCE=/path/to/m1n1/src/hv_tpm.c (checkout with m1n1 PR #76, INTF_ID bit 17)" >&2
    exit 1
fi
echo "AppleTpmCrb: parity source: $m1n1_hv_tpm"
m1n1_dir=$(CDPATH= cd -- "$(dirname -- "$m1n1_hv_tpm")/.." 2>/dev/null && pwd) || m1n1_dir=
if [ -n "$m1n1_dir" ] && command -v git >/dev/null 2>&1 \
        && git -C "$m1n1_dir" rev-parse --git-dir >/dev/null 2>&1; then
    m1n1_branch=$(git -C "$m1n1_dir" symbolic-ref -q --short HEAD || echo detached)
    echo "AppleTpmCrb: parity source git HEAD $(git -C "$m1n1_dir" rev-parse HEAD) branch $m1n1_branch"
else
    echo "AppleTpmCrb: parity source is not inside a git worktree (no HEAD or branch to report)"
fi
if [ "$have_python" -eq 1 ]; then
    "$python" -B "$root/tests/check_hv_tpm_parity.py" "$m1n1_hv_tpm"
else
    echo "AppleTpmCrb: SKIP m1n1 hv_tpm.c parity check (no $python)"
fi

echo "AppleTpmCrb: host tests passed"
