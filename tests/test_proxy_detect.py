#!/usr/bin/env python3
"""Checks bin/speedmod-run's PE import detection against synthetic executables."""
import pathlib
import struct
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
WRAPPER = ROOT / "bin" / "speedmod-run"
FILE_ALIGN = 0x200


def build_pe(imports, embedded_pck, zero_vsize=False):
    """A minimal PE32+ whose import table names `imports`.

    With embedded_pck, a section shaped like Godot's embedded data file sits before
    .idata: VirtualSize 8, but a raw size large enough to cover .idata's RVA.
    With zero_vsize, .idata has VirtualSize 0, as some older linkers write.
    """
    sections = [(b".text", 0x1000, 0x200, b"\xc3")]
    if embedded_pck:
        sections.append((b"pck", 0x2000, 8, b"GDPC"))
    idata_rva = 0x3000

    # Import descriptors (one per DLL plus a null terminator), then the names.
    names_off = 20 * (len(imports) + 1)
    names = b""
    descriptors = b""
    for dll in imports:
        descriptors += struct.pack("<IIIII", 0, 0, 0, idata_rva + names_off + len(names), 0)
        names += dll.encode() + b"\0"
    descriptors += b"\0" * 20
    idata = descriptors + names
    sections.append((b".idata", idata_rva, 0 if zero_vsize else len(idata), idata))

    header_size = FILE_ALIGN
    body = b""
    table = b""
    for name, rva, vsize, data in sections:
        raw_ptr = header_size + len(body)
        raw = data.ljust(FILE_ALIGN, b"\0")
        # The pck section's raw size is far larger than the bytes this file holds.
        raw_size = 0x200000 if name == b"pck" else len(raw)
        table += struct.pack("<8sIIIIIIHHI", name, vsize, rva, raw_size, raw_ptr, 0, 0, 0, 0, 0)
        body += raw

    opt = bytearray(240)
    struct.pack_into("<H", opt, 0, 0x20B)
    struct.pack_into("<I", opt, 108, 16)  # NumberOfRvaAndSizes
    struct.pack_into("<II", opt, 112 + 8, idata_rva, len(idata))
    coff = struct.pack("<HHIIIHH", 0x8664, len(sections), 0, 0, 0, len(opt), 0x22)
    dos = bytearray(64)
    dos[0:2] = b"MZ"
    struct.pack_into("<I", dos, 0x3C, 64)
    header = bytes(dos) + b"PE\0\0" + coff + bytes(opt) + table
    assert len(header) <= header_size
    return header.ljust(header_size, b"\0") + body


def detect(exe):
    script = (
        'eval "$(sed -n \'/^detect_proxy_for_exe()/,/^}/p\' "$1")"; '
        'detect_proxy_for_exe "$2"'
    )
    result = subprocess.run(["bash", "-c", script, "detect", str(WRAPPER), str(exe)],
                            capture_output=True, text=True)
    return result.stdout.strip() if result.returncode == 0 else None


CASES = [
    (["KERNEL32.dll", "dwmapi.dll"], False, False, "dwmapi"),
    (["KERNEL32.dll", "dwmapi.dll"], True, False, "dwmapi"),
    (["VERSION.dll", "dwmapi.dll"], True, False, "version"),
    (["KERNEL32.dll"], True, False, None),
    (["KERNEL32.dll", "dwmapi.dll"], False, True, "dwmapi"),
]

failed = 0
with tempfile.TemporaryDirectory() as tmp:
    for i, (imports, pck, zero_vsize, expected) in enumerate(CASES):
        exe = pathlib.Path(tmp) / f"case{i}.exe"
        exe.write_bytes(build_pe(imports, pck, zero_vsize))
        got = detect(exe)
        status = "ok" if got == expected else "FAIL"
        failed += got != expected
        print(f"[{status}] imports={imports} embedded_pck={pck} zero_vsize={zero_vsize}: "
              f"expected {expected}, got {got}")

sys.exit(1 if failed else 0)
