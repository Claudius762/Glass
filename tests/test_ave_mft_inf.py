#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""AppleAve.inx must register the encoder plug-in exactly as the plug-in registers itself.

The driver package installs AuroraVideoEncMft.dll and writes the entries that
``regsvr32 AuroraVideoEncMft.dll`` would write. Both descriptions are parsed
here, the INF and DllRegisterServer in the C++ source, and compared as registry
contents: a name, class id, format or flag changed on one side only fails.
"""

from __future__ import annotations

import importlib.util
import re
import struct
import sys
import unittest
import uuid
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
INX = REPO / "drivers/AppleAve/AppleAve.inx"
CPP = REPO / "drivers/AppleAve/mft/AuroraVideoEncMft.cpp"
DLL = r"%13%\AuroraVideoEncMft.dll"

BASE = "00000000-0000-0010-8000-00aa00389b71"
FOURCC = {"MFMediaType_Video": b"vids", "MFVideoFormat_NV12": b"NV12", "MFVideoFormat_IYUV": b"IYUV",
          "MFVideoFormat_H264": b"H264", "AURORA_MFVideoFormat_HEVC": b"HEVC"}
CATEGORY = {"MFT_CATEGORY_VIDEO_ENCODER": "f79eac7d-e545-4387-bdee-d647d7bde42a"}
FLAG = {"MFT_ENUM_FLAG_HARDWARE": 4}
ATTRIBUTE = {"MFT_ENUM_HARDWARE_URL_Attribute": "2fb866ac-b078-4942-ab6c-003d05cda674",
             "MFT_ENUM_HARDWARE_VENDOR_ID_Attribute": "3aecb0cc-035b-4bcc-8185-2b8d551ef3af",
             "MF_TRANSFORM_ASYNC": "f81a699a-649a-497d-8c73-29f8fed6ad7a"}

# One registry value: (type, contents). Keys and value names are compared in lower case, as Windows does.
Registry = dict[tuple[str, str], tuple[str, object]]


def guid(text: str) -> bytes:
    return uuid.UUID(text).bytes_le


def media_type(name: str) -> bytes:
    return FOURCC[name] + guid(BASE)[4:]


def attribute_blob(url: str, vendor: str) -> bytes:
    """MFGetAttributesAsBlob, as Windows 11 writes it: a table with the hardware URL, the vendor and "asynchronous" = 1, then the strings."""
    texts = [(t + "\0").encode("utf-16-le") for t in (url, vendor)]
    first = 8 + 3 * 32
    table = guid(ATTRIBUTE["MFT_ENUM_HARDWARE_URL_Attribute"]) + struct.pack("<IIII", 31, 0, len(texts[0]), first)
    table += guid(ATTRIBUTE["MFT_ENUM_HARDWARE_VENDOR_ID_Attribute"])
    table += struct.pack("<IIII", 31, 0, len(texts[1]), first + len(texts[0]))
    table += guid(ATTRIBUTE["MF_TRANSFORM_ASYNC"]) + struct.pack("<IIII", 19, 0, 1, 0)
    return b"AFMI" + struct.pack("<I", 3) + table + b"".join(texts)


def registry_from_source(source: str) -> Registry:
    clsids = {}
    for name, args in re.findall(r"DEFINE_GUID\((CLSID_\w+),\s*([^)]*)\)", source):
        n = [int(x, 16) for x in args.split(",")]
        clsids[name] = str(uuid.UUID(fields=(n[0], n[1], n[2], n[3], n[4], int.from_bytes(bytes(n[5:]), "big"))))
    one = re.search(r"static HRESULT RegisterOneEncoder\(.*?\n}", source, re.S).group(0)
    inputs = re.findall(r"\{\s*(\w+),\s*(\w+)\s*\}", re.search(r"inTypes\[\d+\] = \{(.*?)\n    \};", one, re.S).group(1))
    outputs = re.findall(r"\{\s*(\w+),\s*(\w+)\s*\}", re.search(r"outTypes\[\d+\] = \{(.*?)\n    \};", one, re.S).group(1))
    category, flag, n_in, n_out = re.search(
        r"MFTRegister\(clsid, (\w+), .*?,\s*(\w+),\s*(\d+), inTypes, (\d+), outTypes, attrs\)", one, re.S).groups()
    assert (int(n_in), int(n_out)) == (len(inputs), len(outputs))
    # attribute_blob() knows these three and no more.
    assert re.findall(r"attrs->Set(\w+)\((\w+), (\w+)\)", one) == [
        ("String", "MFT_ENUM_HARDWARE_URL_Attribute", "hwUrl"), ("UINT32", "MF_TRANSFORM_ASYNC", "TRUE"),
        ("String", "MFT_ENUM_HARDWARE_VENDOR_ID_Attribute", "kHardwareVendorId")]
    vendor = re.search(r'kHardwareVendorId\[\] = L"(\w+)"', source).group(1)
    threading = re.search(r'model = L"(\w+)"', source).group(1)

    server = re.search(r"DllRegisterServer\(\)\n\{.*?\n\}", source, re.S).group(0)
    policy = re.search(r'HKEY_LOCAL_MACHINE,\s*L"([^"]+)"', server).group(1).replace("\\\\", "\\")
    value = re.search(r'RegSetValueExW\(hPolicy, L"(\w+)", 0, REG_DWORD', server).group(1)
    want: Registry = {(policy.lower(), value.lower()): ("dword", 1)}
    encoders = re.findall(r'RegisterOneEncoder\((\w+),\s*L"([^"]+)",\s*L"([^"]+)",\s*(\w+), dllPath\)', server)
    assert len(encoders) == 2
    for clsid, name, url, subtype in encoders:
        cls = clsids[clsid]
        com = rf"software\classes\clsid\{{{cls}}}"
        mft = rf"software\classes\mediafoundation\transforms\{cls}"
        want[(com, "")] = ("sz", name)
        want[(com + r"\inprocserver32", "")] = ("sz", DLL)
        want[(com + r"\inprocserver32", "threadingmodel")] = ("sz", threading)
        want[(mft, "")] = ("sz", name)
        want[(mft, "mftflags")] = ("dword", FLAG[flag])
        want[(mft, "inputtypes")] = ("binary", b"".join(media_type(t) for pair in inputs for t in pair))
        want[(mft, "outputtypes")] = ("binary", b"".join(
            media_type(subtype if t == "outSubtype" else t) for pair in outputs for t in pair))
        want[(mft, "attributes")] = ("binary", attribute_blob(url, vendor))
        want[(rf"software\classes\mediafoundation\transforms\categories\{CATEGORY[category]}\{cls}", "")] = ("key", None)
    return want


def _catalog_tool():
    path = REPO / "tools/internal/driver/batch-sign-and-catalog.py"
    spec = importlib.util.spec_from_file_location("ave_inf_catalog_tool", path)
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    return module


def _parse_kv_lines(lines: list[str]) -> list[tuple[str, str]]:
    pairs: list[tuple[str, str]] = []
    for line in lines:
        assert "=" in line, f"expected key = value directive: {line}"
        k, v = line.split("=", 1)
        pairs.append((k.strip().lower(), v.strip()))
    return pairs


def _parse_com_section(
    sections: dict[str, list[str]],
    strings: dict[str, str],
    tool,
) -> tuple[Registry, list[dict[str, str]]]:
    assert "appleave_install.nt.com" in sections, "missing declarative [AppleAve_Install.NT.COM] section"
    com_entries: Registry = {}
    classes: list[dict[str, str]] = []

    com_directives = _parse_kv_lines(sections["appleave_install.nt.com"])
    assert com_directives, "[AppleAve_Install.NT.COM] has no directives"
    for key, rhs in com_directives:
        assert key == "addcomserver", f"unexpected directive in [AppleAve_Install.NT.COM]: {key} = {rhs}"
        fields = [
            tool._unquote_inf_value(tool._expand_inf_strings(x, strings))
            for x in tool._split_csv_respecting_quotes(rhs)
        ]
        assert len(fields) == 3, f"AddComServer requires server-name, [flags], server-section: {rhs}"
        server_name, flags, server_section = fields
        assert server_name, f"AddComServer missing server name: {rhs}"
        assert flags in ("", "0", "0x0"), f"unexpected AddComServer flags {flags!r}: {rhs}"
        sec_key = server_section.lower()
        assert sec_key in sections, f"missing COM server section [{server_section}]"

        server_type: int | None = None
        server_binary: str | None = None
        class_specs: list[str] = []
        for skey, srhs in _parse_kv_lines(sections[sec_key]):
            if skey == "servertype":
                server_type = int(tool._unquote_inf_value(tool._expand_inf_strings(srhs, strings)), 0)
            elif skey == "serverbinary":
                server_binary = tool._unquote_inf_value(tool._expand_inf_strings(srhs, strings))
            elif skey == "addcomclass":
                class_specs.append(srhs)
            else:
                raise AssertionError(f"unexpected directive in [{server_section}]: {skey} = {srhs}")

        assert server_type == 1, f"[{server_section}] ServerType must be 1 (in-proc), got {server_type!r}"
        assert server_binary, f"[{server_section}] missing ServerBinary"
        assert class_specs, f"[{server_section}] must declare at least one AddComClass"

        for crhs in class_specs:
            cfields = [
                tool._unquote_inf_value(tool._expand_inf_strings(x, strings))
                for x in tool._split_csv_respecting_quotes(crhs)
            ]
            assert len(cfields) == 3, f"AddComClass requires {{clsid}}, [flags], class-section: {crhs}"
            clsid_raw, cflags, class_section = cfields
            assert re.fullmatch(
                r"\{[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}\}",
                clsid_raw,
            ), f"invalid braced CLSID in AddComClass: {clsid_raw!r}"
            assert cflags in ("", "0", "0x0"), f"unexpected AddComClass flags {cflags!r}: {crhs}"
            csec_key = class_section.lower()
            assert csec_key in sections, f"missing COM class section [{class_section}]"

            threading: str | None = None
            description: str | None = None
            for ckey, cval in _parse_kv_lines(sections[csec_key]):
                expanded = tool._unquote_inf_value(tool._expand_inf_strings(cval, strings))
                if ckey == "threadingmodel":
                    threading = expanded
                elif ckey == "description":
                    description = expanded
                else:
                    raise AssertionError(f"unexpected directive in [{class_section}]: {ckey} = {cval}")

            assert threading in {"Apartment", "Both", "Free", "Neutral"}, (
                f"[{class_section}] invalid ThreadingModel: {threading!r}"
            )
            assert description, f"[{class_section}] missing Description"

            cls = str(uuid.UUID(clsid_raw[1:-1]))
            com = rf"software\classes\clsid\{{{cls}}}"
            for reg_key, entry in (
                ((com, ""), ("sz", description)),
                ((com + r"\inprocserver32", ""), ("sz", server_binary)),
                ((com + r"\inprocserver32", "threadingmodel"), ("sz", threading)),
            ):
                assert reg_key not in com_entries, f"duplicate COM registration in INF: {reg_key}"
                com_entries[reg_key] = entry
            classes.append({
                "server": server_name,
                "clsid": cls,
                "binary": server_binary,
                "threading": threading,
                "description": description,
            })

    return com_entries, classes


def registry_from_inf(path: Path) -> tuple[Registry, dict[str, list[str]], list[dict[str, str]]]:
    tool = _catalog_tool()
    sections: dict[str, list[str]] = {}
    current: list[str] = []
    for line in tool._logical_inf_lines(tool._decode_inf_bytes(path.read_bytes())):
        if line.startswith("[") and line.endswith("]"):
            current = sections.setdefault(line[1:-1].lower(), [])
        else:
            current.append(line)
    strings = tool.parse_inf(path).strings
    install = dict(re.split(r"\s*=\s*", line, maxsplit=1) for line in sections["appleave_install.nt"])
    got: Registry = {}
    for name in re.split(r"\s*,\s*", install["AddReg"]):
        for line in sections[name.lower()]:
            f = [tool._unquote_inf_value(tool._expand_inf_strings(x, strings)) for x in tool._split_csv_respecting_quotes(line)]
            assert f[0] == "HKLM", line
            key, value, flags = f[1].lower(), (f[2] if len(f) > 2 else "").lower(), int(f[3], 0) if len(f) > 3 and f[3] else 0
            assert not key.startswith(r"software\classes\clsid"), (
                f"COM CLSID must be declared in [AppleAve_Install.NT.COM], not raw AddReg: {line}"
            )
            data = f[4:]
            if flags == 0x10:
                entry = ("key", None)
            elif flags == 0x00010001:
                entry = ("dword", int(data[0], 0))
            elif flags == 0x00000001:
                assert all(re.fullmatch(r"[0-9a-f]{2}", x) for x in data), line
                entry = ("binary", bytes(int(x, 16) for x in data))
            elif flags == 0:
                assert len(data) == 1, line
                entry = ("sz", data[0])
            else:
                raise AssertionError(f"unexpected AddReg flags {flags:#x}: {line}")
            assert (key, value) not in got, f"twice in the INF: {line}"
            got[(key, value)] = entry

    com_entries, com_classes = _parse_com_section(sections, strings, tool)
    for reg_key, entry in com_entries.items():
        assert reg_key not in got, f"COM key duplicated in AddReg and [AppleAve_Install.NT.COM]: {reg_key}"
        got[reg_key] = entry
    return got, sections, com_classes


class AveMftInfTests(unittest.TestCase):
    maxDiff = None

    def test_inf_writes_what_the_plugin_registers(self) -> None:
        got, _, _ = registry_from_inf(INX)
        self.assertEqual(got, registry_from_source(CPP.read_text(encoding="utf-8")))

    def test_com_classes_use_declarative_nt_com_section(self) -> None:
        _, sections, com_classes = registry_from_inf(INX)
        self.assertEqual(len(com_classes), 2)
        self.assertEqual({c["binary"] for c in com_classes}, {DLL})
        self.assertEqual({c["threading"] for c in com_classes}, {"Both"})
        for line in sections["appleave_mft_addreg"]:
            self.assertNotIn(r"software\classes\clsid", line.lower())

    def test_the_file_is_installed_where_the_entries_point(self) -> None:
        _, sections, _ = registry_from_inf(INX)
        self.assertIn("CopyFiles = DriverCopyFiles", sections["appleave_install.nt"])
        self.assertIn("AuroraVideoEncMft.dll", sections["drivercopyfiles"])
        self.assertIn("AuroraVideoEncMft.dll = 1,,", sections["sourcedisksfiles"])
        self.assertEqual(sections["destinationdirs"], ["DefaultDestDir = 13"])

    def test_the_build_puts_the_plugin_into_the_package(self) -> None:
        build = (REPO / "drivers/AppleAve/build-macos.sh").read_text(encoding="utf-8")
        self.assertLess(build.index('OUT_DIR=$out "$driver/mft/build-macos.sh"'), build.index("aurora_kmdf_build_driver AppleAve"))
        self.assertIn('OUT_DIR="${OUT_DIR:-', (REPO / "drivers/AppleAve/mft/build-macos.sh").read_text(encoding="utf-8"))


if __name__ == "__main__":
    unittest.main()
