#!/bin/zsh
# SPDX-License-Identifier: MIT
# Cross-build AppleDisplay.sys (WDDM KMDOD display-only miniport).
set -euo pipefail

source "${0:A:h:h:h}/tools/internal/driver/kmdf-build-common.sh"
aurora_kmdf_init "${0:A:h}" apple-display
KMDF_MODEL=wdm
KMDF_OPT_FLAGS=()
KMDF_GS_FLAG=/GS
KMDF_EXTRA_REQUIRED=(
    "$wdk_include/km/dispmprt.h" "$sdk_include/shared/d3dkmdt.h"
    "$wdk_lib/displib.lib"
)
KMDF_EXTRA_CFLAGS=(/DAPPLE_DISPLAY_DIRECT_SESSION=1 /DAPPLE_DISPLAY_DIRECT_BURST=0)
if [[ -n ${AGXW_EXTRA_DEFINES:-} ]]; then
    KMDF_EXTRA_CFLAGS+=(${=AGXW_EXTRA_DEFINES})
fi
KMDF_EXTRA_LIBS=("$wdk_lib/displib.lib")
KMDF_REQUIRE_IMPORTS=("Name: ntoskrnl.exe")
KMDF_DEFER_FINISH=1

python3 "$project_dir/tests/check-kernel-safety.py" || exit 3

aurora_kmdf_build_driver AppleDisplay "$driver/AppleDisplay.inx" \
    "$driver/../AppleDart/AppleDartCore.c" \
    "$driver/../AppleDart/AppleDartX1n1Core.c" \
    "$driver/../AppleDart/AppleDartX1n1Platform.c" \
    "$driver/../AppleDart/AppleDartHandoffCore.c" \
    "$driver/../AppleDart/AppleDartInheritedLookupCore.c" \
    "$driver/../AppleDart/AppleDartT8110HandoffMmioCore.c" \
    "$driver/../AppleDcp/AppleDcpRtkitTransportCore.c" \
    "$driver/../AppleDcp/AppleDcpAfkTransportCore.c" \
    "$driver/../AppleDcp/AppleDcpIbootCore.c" \
    "$driver/../AppleDcp/AppleDcpIbootPolicyCore.c" \
    "$driver/../AppleDcp/AppleDcpIbootRuntimeCore.c" \
    "$driver/../AppleDcp/AppleDcpServiceCore.c" \
    "$driver/../AppleDcp/AppleDcpDcpepCore.c" \
    "$driver/../AppleDcp/AppleDcpDcpepRuntimeCore.c" \
    "$driver/../AppleDcp/AppleDcpIomfbCore.c" \
    "$driver/../AppleDcp/AppleDcpIomfbV27Core.c" \
    "$driver/../AppleDcp/AppleDcpIomfbV26Core.c" \
    "$driver/../AppleDcp/AppleDcpIomfbV26ClientCore.c" \
    "$driver/../AppleDcp/AppleDcpSystemV26Core.c" \
    "$driver/../AppleRtkit/AppleAfkCore.c" \
    "$driver/../AppleRtkit/AppleAfkRuntimeCore.c" \
    "$driver/../AppleRtkit/AppleAscCore.c" \
    "$driver/../AppleRtkit/AppleRtkitCore.c" \
    "$driver/../AppleRtkit/AppleRtkitRuntimeCore.c" \
    "$driver/AppleDisplayDartPlatform.c" \
    "$driver/AppleDisplayDcpPlatform.c" \
    "$driver/AppleDisplayDcpResourceCore.c" \
    "$driver/AppleDisplayDirectCore.c" \
    "$driver/AppleDisplayDirectPlatform.c" \
    "$driver/AppleDisplayDirectSessionCore.c" \
    "$driver/AppleDisplayDirectScanoutCore.c" \
    "$driver/AppleDisplayDirectSessionPlatform.c" \
    "$driver/AppleDisplayDirectDmmCore.c" \
    "$driver/AppleDisplayRtkitPlatform.c" \
    "$driver/AppleDisplayBrightnessCore.c" \
    "$driver/AppleDisplayCursorCore.c" \
    "$driver/AppleDisplayIomfbModeCore.c" \
    "$driver/AppleDisplayModeCore.c" \
    "$driver/AppleDisplayEdidCore.c" \
    "$driver/AppleDisplayPresentCore.c" \
    "$driver/AppleDisplayScanoutMapCore.c" \
    "$driver/AppleDisplayScanoutStateCore.c" \
    "$driver/AppleDisplaySwapCore.c" \
    "$driver/AppleDisplayTransactionCore.c" \
    "$driver/AppleDisplayIsrCore.c" \
    "$driver/AppleDisplay.c" \
    "$driver/AppleDisplayAsync.c" \
    "$driver/AppleDisplayInterfaces.c"

security_instrumented=0
for object in "${objects[@]}"; do
    if [[ $("$readobj" --symbols "$object") == *"Name: __security_check_cookie"* ]]; then
        security_instrumented=1
        break
    fi
done
(( security_instrumented == 1 )) || { print -u2 "AppleDisplay objects are not /GS instrumented"; exit 3; }

load_config=$("$readobj" --coff-load-config "$out/AppleDisplay.sys")
[[ $load_config == *"SecurityCookie: 0x"* &&
   $load_config != *"SecurityCookie: 0x0"* &&
   $load_config == *"CF_INSTRUMENTED"* ]] || {
    print -u2 "AppleDisplay is missing /GS or Control Flow Guard metadata"; exit 3
}

python3 - "$out/AppleDisplay.sys" <<'PY'
import sys
data = open(sys.argv[1], "rb").read()
if data.find("\\Device\\DxgKrnl".encode("utf-16-le")) < 0:
    raise SystemExit("missing dxgkrnl loader string; displib KMDOD shim not linked")
if data.find(b"DISPLAY\\") < 0:
    raise SystemExit("missing DISPLAY\\ monitor-HWID prefix; EDID core not linked")
PY

aurora_kmdf_finish AppleDisplay "$out/AppleDisplay.sys" "$out/AppleDisplay.pdb" "$out/AppleDisplay.inf"
