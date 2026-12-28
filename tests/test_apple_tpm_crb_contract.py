#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Source contract for drivers/AppleTpmCrb, the shared TPM 2.0 CRB contract.

m1n1's EL2 CRB device (src/hv_tpm.c), Project Mu's ACPI tables and this
repository's host transport all describe the same TPM. The C core
(AppleTpmCrbCore.{h,c}) is the one place the register layout, the INTF_ID
probe value, the wire frame checks, the failure frame and the ACPI/MSFT0101
encoding are stated. These tests pin that statement and the Python mirror in
host/tpm_host.py, so a change on either side that forgets the other fails
here before it reaches a boot.
"""

from __future__ import annotations

import ast
import importlib.util
import os
import re
import subprocess
import sys
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
DRIVER = REPO / "drivers" / "AppleTpmCrb"
HEADER = DRIVER / "AppleTpmCrbCore.h"
SOURCE = DRIVER / "AppleTpmCrbCore.c"
HOST = DRIVER / "host" / "tpm_host.py"
C_TESTS = DRIVER / "tests" / "AppleTpmCrbCoreTests.c"
PARITY = DRIVER / "tests" / "check_hv_tpm_parity.py"
M1N1 = REPO.parent / "m1n1"

# The Python mirror may import only the standard library modules below.
ALLOWED_HOST_IMPORTS = {
    "__future__", "hashlib", "json", "os", "pathlib", "shutil", "socket",
    "struct", "subprocess", "tempfile", "time", "typing",
}

# The CRB register offsets and the wire/ACPI values, written out literally.
EXPECTED_DEFINES = {
    "NTASI_TPM_LOC_STATE": 0x000,
    "NTASI_TPM_LOC_CTRL": 0x008,
    "NTASI_TPM_LOC_STS": 0x00C,
    "NTASI_TPM_INTF_ID": 0x030,
    "NTASI_TPM_CTRL_EXT": 0x038,
    "NTASI_TPM_CTRL_REQ": 0x040,
    "NTASI_TPM_CTRL_STS": 0x044,
    "NTASI_TPM_CTRL_CANCEL": 0x048,
    "NTASI_TPM_CTRL_START": 0x04C,
    "NTASI_TPM_INT_ENABLE": 0x050,
    "NTASI_TPM_INT_STS": 0x054,
    "NTASI_TPM_CTRL_CMD_SIZE": 0x058,
    "NTASI_TPM_CMD_LADDR": 0x05C,
    "NTASI_TPM_CMD_HADDR": 0x060,
    "NTASI_TPM_CTRL_RSP_SIZE": 0x064,
    "NTASI_TPM_CTRL_RSP_ADDR": 0x068,
    "NTASI_TPM_DATA_BUFFER": 0x080,
    "NTASI_TPM_LOCALITY_SIZE": 0x1000,
    "NTASI_TPM_DATA_SIZE": 0xF80,
    "NTASI_TPM_CTRL_AREA_OFFSET": 0x40,
    "NTASI_TPM_ST_NO_SESSIONS": 0x8001,
    "NTASI_TPM_ST_SESSIONS": 0x8002,
    "NTASI_TPM_RC_SUCCESS": 0x0,
    "NTASI_TPM_RC_INITIALIZE": 0x100,
    "NTASI_TPM_RC_FAILURE": 0x101,
    "NTASI_TPM_HEADER_LEN": 10,
    "NTASI_TPM_CC_GET_CAPABILITY": 0x17A,
    "NTASI_TPM_CAP_TPM_PROPERTIES": 0x6,
    "NTASI_TPM_PT_MANUFACTURER": 0x105,
    "NTASI_TPM_PROBE_LEN": 22,
    "NTASI_TPM2_ACPI_TABLE_LENGTH": 52,
    "NTASI_TPM2_ACPI_REVISION": 4,
    "NTASI_TPM2_ACPI_FLAGS_OFFSET": 36,
    "NTASI_TPM2_ACPI_CONTROL_AREA_OFFSET": 40,
    "NTASI_TPM2_ACPI_START_METHOD_OFFSET": 48,
    "NTASI_TPM2_ACPI_PLATFORM_CLASS_MASK": 0xFFFF,
    "NTASI_TPM2_ACPI_PLATFORM_CLASS_CLIENT": 0,
    "NTASI_TPM2_ACPI_START_METHOD_CRB": 7,
    "NTASI_TPM2_ACPI_OEM_REVISION": 1,
    "NTASI_TPM2_ACPI_CREATOR_REVISION": 1,
    "NTASI_TPM_ACPI_HID_LENGTH": 8,
    "NTASI_TPM_ACPI_CRS_QWORD_TAG": 0x8A,
    "NTASI_TPM_ACPI_CRS_DESCRIPTOR_LENGTH": 43,
    "NTASI_TPM_ACPI_CRS_END_TAG": 0x79,
    "NTASI_TPM_ACPI_CRS_SIZE": 48,
}

EXPECTED_STRINGS = {
    "NTASI_TPM_ACPI_HID": "MSFT0101",
    "NTASI_TPM2_ACPI_SIGNATURE": "TPM2",
    "NTASI_TPM2_ACPI_OEM_ID": "AURORA",
    "NTASI_TPM2_ACPI_OEM_TABLE_ID": "AURATPM0",
    "NTASI_TPM2_ACPI_CREATOR_ID": "AUR ",
}

CORE_FUNCTIONS = (
    "ntasi_tpm_control_area",
    "ntasi_tpm_cmd_frame_check",
    "ntasi_tpm_rsp_frame_check",
    "ntasi_tpm_failure_frame",
    "ntasi_tpm_backend_finalize",
    "ntasi_tpm_build_probe",
    "ntasi_tpm_acpi_checksum",
    "ntasi_tpm_acpi_build_tpm2",
    "ntasi_tpm_acpi_build_crs",
)

# The wire frames the host side sends, literal bytes.
GOLDEN_PROBE = bytes([
    0x80, 0x01, 0x00, 0x00, 0x00, 0x16, 0x00, 0x00, 0x01, 0x7a,
    0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x01, 0x05, 0x00, 0x00, 0x00, 0x01,
])
GOLDEN_FAILURE = bytes([
    0x80, 0x01, 0x00, 0x00, 0x00, 0x0a, 0x00, 0x00, 0x01, 0x01,
])


def c_defines(text):
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    text = re.sub(r"//[^\n]*", " ", text)
    text = text.replace("\\\n", " ")
    defines = {}
    for match in re.finditer(
            r"^[ \t]*#define[ \t]+([A-Za-z_][A-Za-z0-9_]*)[ \t]+(.+?)[ \t]*$",
            text, re.MULTILINE):
        defines[match.group(1)] = match.group(2).strip()
    return defines


def c_value(name, defines, seen=()):
    if name in seen:
        raise AssertionError("recursive define %s" % name)
    expression = defines[name]
    expression = re.sub(r"BIT\((\w+)\)", r"(1 << \1)", expression)
    expression = re.sub(r"\(\s*u?int(?:8|16|32|64)_t\s*\)", "", expression)
    expression = re.sub(r"\b(0x[0-9a-fA-F]+|\d+)[uUlL]+\b", r"\1", expression)

    def replace_identifier(match):
        token = match.group(0)
        if re.fullmatch(r"0x[0-9a-fA-F]+|\d+", token):
            return token
        return "(%d)" % c_value(token, defines, seen + (name,))

    expression = re.sub(
        r"\b[A-Za-z_][A-Za-z0-9_]*\b|\b0x[0-9a-fA-F]+\b|\b\d+\b",
        replace_identifier, expression)
    if not re.fullmatch(r"[0-9a-fA-FxX()|<>&~+\-*/%\s]+", expression):
        raise AssertionError("cannot evaluate %s = %s" % (name, defines[name]))
    return int(eval(expression, {"__builtins__": {}}, {}))


def load_host_module():
    spec = importlib.util.spec_from_file_location("ntasi_tpm_host", HOST)
    module = importlib.util.module_from_spec(spec)
    sys.modules["ntasi_tpm_host"] = module
    spec.loader.exec_module(module)
    return module


class AppleTpmCrbSourceContract(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.header = HEADER.read_text(encoding="utf-8")
        cls.source = SOURCE.read_text(encoding="utf-8")
        cls.c_tests = C_TESTS.read_text(encoding="utf-8")
        cls.defines = c_defines(cls.header)
        cls.host = load_host_module()

    def test_shared_numeric_defines_are_pinned(self):
        for name, expected in EXPECTED_DEFINES.items():
            self.assertIn(name, self.defines, "%s missing from %s" % (name, HEADER.name))
            self.assertEqual(c_value(name, self.defines), expected, name)

    def test_shared_string_defines_are_pinned(self):
        for name, expected in EXPECTED_STRINGS.items():
            self.assertIn(name, self.defines, "%s missing" % name)
            self.assertEqual(self.defines[name].strip('"'), expected, name)

    def test_intf_id_is_crb_with_deliberate_capability_clears(self):
        value = c_value("NTASI_TPM_INTF_ID_VALUE", self.defines)
        self.assertEqual(value, (1 << 0) | (1 << 4) | (1 << 14) | (1 << 17))
        self.assertEqual(value, 0x00024011)
        self.assertTrue(value & (1 << 17))       # InterfaceSelector = CRB
        self.assertFalse(value & (1 << 16))      # CapCRBIdleBypass clear
        self.assertFalse(value & (1 << 15))      # CapLocality clear
        self.assertIn("1u << 17", re.sub(r"\s+", " ", self.header))

    def test_control_area_is_ctrl_req_not_the_locality_base(self):
        self.assertEqual(c_value("NTASI_TPM_CTRL_AREA_OFFSET", self.defines),
                         c_value("NTASI_TPM_CTRL_REQ", self.defines))
        self.assertEqual(c_value("NTASI_TPM_CTRL_REQ", self.defines), 0x40)
        build = self.source[self.source.index("ntasi_tpm_acpi_build_tpm2("):]
        build = build[:build.index("\n}\n")]
        self.assertIn("ntasi_tpm_control_area(locality_base)", build)
        self.assertIn("NTASI_TPM2_ACPI_CONTROL_AREA_OFFSET, control_area", build)
        self.assertNotIn("NTASI_TPM2_ACPI_CONTROL_AREA_OFFSET, locality_base",
                         build)

    def test_core_functions_are_declared_and_defined(self):
        header_call = re.sub(r"\s+", " ", self.header)
        for name in CORE_FUNCTIONS:
            self.assertIn(name + "(", header_call, "declaration of " + name)
            self.assertRegex(self.source, r"(?m)^%s\(" % re.escape(name),
                             "definition of " + name)

    def test_header_is_portable_c_without_os_dependencies(self):
        includes = re.findall(r"(?m)^#include\s+<([^>]+)>", self.header)
        self.assertEqual(sorted(includes),
                         ["stdbool.h", "stddef.h", "stdint.h"])
        includes_c = re.findall(r"(?m)^#include\s+<([^>]+)>", self.source)
        self.assertEqual(includes_c, ["string.h"])

    def test_tpm2_table_layout_fields(self):
        # Offsets are pinned through the constants and the builder body.
        self.assertEqual(c_value("NTASI_TPM2_ACPI_TABLE_LENGTH", self.defines),
                         52)
        self.assertEqual(c_value("NTASI_TPM2_ACPI_CONTROL_AREA_OFFSET",
                                 self.defines), 40)
        self.assertEqual(c_value("NTASI_TPM2_ACPI_START_METHOD_OFFSET",
                                 self.defines), 48)
        self.assertEqual(c_value("NTASI_TPM2_ACPI_FLAGS_OFFSET", self.defines),
                         36)
        self.assertIn("NTASI_TPM2_ACPI_START_METHOD_CRB", self.header)
        self.assertIn('"MSFT0101"', self.header)

    def test_host_module_uses_only_the_standard_library(self):
        tree = ast.parse(HOST.read_text(encoding="utf-8"))
        imported = set()
        for node in ast.walk(tree):
            if isinstance(node, ast.Import):
                imported.update(alias.name.split(".")[0] for alias in node.names)
            elif isinstance(node, ast.ImportFrom) and node.module:
                imported.add(node.module.split(".")[0])
        self.assertTrue(imported <= ALLOWED_HOST_IMPORTS,
                        "unexpected imports: %s" % sorted(imported - ALLOWED_HOST_IMPORTS))

    def test_host_module_exposes_the_m1n1_api(self):
        for name in ("TpmProfile", "SwtpmEngine", "MssimEngine", "probe",
                     "parse_response"):
            self.assertTrue(callable(getattr(self.host, name, None)),
                            "tpm_host.%s missing" % name)
        for name in ("open", "close"):
            self.assertTrue(callable(getattr(self.host.TpmProfile, name, None)))
        for name in ("start", "stop", "send"):
            self.assertTrue(callable(getattr(self.host.SwtpmEngine, name, None)))
        self.assertTrue(callable(getattr(self.host.MssimEngine, "send", None)))
        self.assertIsNone(self.host.TpmProfile("/nonexistent").dir)

    def test_host_constants_mirror_the_c_header(self):
        pairs = [
            ("TPM_RSP_HEADER_LEN", "NTASI_TPM_HEADER_LEN"),
            ("TPM_DATA_SIZE", "NTASI_TPM_DATA_SIZE"),
            ("TPM_ST_NO_SESSIONS", "NTASI_TPM_ST_NO_SESSIONS"),
            ("TPM_ST_SESSIONS", "NTASI_TPM_ST_SESSIONS"),
            ("TPM_RC_SUCCESS", "NTASI_TPM_RC_SUCCESS"),
            ("TPM_RC_INITIALIZE", "NTASI_TPM_RC_INITIALIZE"),
            ("TPM_RC_FAILURE", "NTASI_TPM_RC_FAILURE"),
            ("TPM2_CC_GET_CAPABILITY", "NTASI_TPM_CC_GET_CAPABILITY"),
            ("TPM_CAP_TPM_PROPERTIES", "NTASI_TPM_CAP_TPM_PROPERTIES"),
            ("TPM_PT_MANUFACTURER", "NTASI_TPM_PT_MANUFACTURER"),
        ]
        for host_name, header_name in pairs:
            self.assertEqual(getattr(self.host, host_name),
                             c_value(header_name, self.defines), host_name)

    def test_golden_frames_agree_between_c_tests_and_python(self):
        self.assertEqual(self.host.probe_command(), GOLDEN_PROBE)
        self.assertEqual(self.host.failure_response(), GOLDEN_FAILURE)
        self.assertIn("TPM2_GetCapability", self.host.probe_command.__doc__)
        # The C test suite pins the same literal bytes.
        c_probe = ", ".join("0x%02x" % byte for byte in GOLDEN_PROBE[:10])
        c_failure = ", ".join("0x%02x" % byte for byte in GOLDEN_FAILURE)
        self.assertIn(c_probe, self.c_tests)
        self.assertIn(c_failure, self.c_tests)

    def test_host_path_matches_the_m1n1_loader_convention(self):
        self.assertTrue(HOST.is_file())
        self.assertEqual(HOST.parts[-4:],
                         ("drivers", "AppleTpmCrb", "host", "tpm_host.py"))

    def test_run_host_tests_script_is_discovered_by_platform_runner(self):
        script = DRIVER / "tests" / "run-host-tests.sh"
        self.assertTrue(script.is_file())
        self.assertTrue(os.access(str(script), os.X_OK),
                        "run-host-tests.sh must be executable")
        runner = (REPO / "tests" / "run-platform-host-tests.sh").read_text(
            encoding="utf-8")
        self.assertIn('"$repo_root"/drivers/Apple*/tests/run-host-tests.sh',
                      runner)

    @unittest.skipUnless((M1N1 / "src" / "hv_tpm.c").is_file(),
                         "sibling m1n1 checkout not present")
    def test_m1n1_hv_tpm_c_agrees_with_the_core(self):
        result = subprocess.run(
            [sys.executable, "-B", str(PARITY), str(M1N1 / "src" / "hv_tpm.c")],
            capture_output=True, text=True)
        self.assertEqual(result.returncode, 0,
                         result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
