# SPDX-License-Identifier: MIT
"""Host tests for the Windows launcher's TPM handoff wiring."""

import subprocess
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
LAUNCHER = ROOT / "targets" / "j414s" / "launch-windows.sh"


class WindowsTpmLauncherTests(unittest.TestCase):
    def setUp(self):
        self.source = LAUNCHER.read_text(encoding="utf-8")

    def test_launcher_attaches_tpm_before_run_guest_starts(self):
        guard = self.source.index(
            "grep -Fq -- '--attach-tpm' \"$RUN_GUEST_TOOL\""
        )
        attach = self.source.index("RUN_GUEST_ARGS+=(--attach-tpm)")
        invoke = self.source.index(
            '"$PYTHON" proxyclient/tools/run_guest.py')
        self.assertLess(guard, attach)
        self.assertLess(attach, invoke)
        self.assertIn("--abort-on-script-error", self.source)

    def test_launcher_forwards_optional_swtpm_profile_and_create(self):
        self.assertIn('if [[ -n "${AURORADBG_TPM_PROFILE:-}" ]]; then', self.source)
        self.assertIn('RUN_GUEST_ARGS+=(--tpm-profile "$AURORADBG_TPM_PROFILE")',
                      self.source)
        self.assertIn('AURORADBG_TPM_CREATE=1 requires AURORADBG_TPM_PROFILE',
                      self.source)
        self.assertIn("RUN_GUEST_ARGS+=(--tpm-create)", self.source)

    def test_launcher_uses_the_same_run_guest_tool_for_ramdisk_and_normal_boot(self):
        self.assertEqual(
            self.source.count(
                'RUN_GUEST_TOOL="$M1N1_DIR/proxyclient/tools/run_guest.py"'
            ),
            1,
        )
        # The final invocation stays literal: test_mu pins it after the
        # backing-pool block. It runs with M1N1_DIR as the working directory.
        self.assertEqual(
            self.source.count(
                '"$PYTHON" proxyclient/tools/run_guest.py \\'
            ),
            2,
        )

    def test_launcher_script_syntax(self):
        subprocess.run(["bash", "-n", str(LAUNCHER)], check=True)


if __name__ == "__main__":
    unittest.main()
