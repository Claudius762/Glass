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

# Cross-check the C core and the host transport against the m1n1 side when
# the sibling checkout is present. That tree is read-only for this suite.
m1n1_hv_tpm=${M1N1_TPM_SOURCE:-"$root/../../../m1n1/src/hv_tpm.c"}
if [ -r "$m1n1_hv_tpm" ] && [ "$have_python" -eq 1 ]; then
    "$python" -B "$root/tests/check_hv_tpm_parity.py" "$m1n1_hv_tpm"
elif [ -r "$m1n1_hv_tpm" ]; then
    echo "AppleTpmCrb: SKIP m1n1 hv_tpm.c parity check (no $python)"
else
    echo "AppleTpmCrb: SKIP m1n1 hv_tpm.c parity check (no $m1n1_hv_tpm)"
fi

echo "AppleTpmCrb: host tests passed"
