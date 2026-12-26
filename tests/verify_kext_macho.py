#!/usr/bin/env python3
"""Strict Mach-O x86_64 KEXT bundle & symbol gate for AMDS0ixSleep CI/CD."""

import argparse
import os
import plistlib
import struct
import sys

MH_MAGIC_64 = 0xFEEDFACF
FAT_MAGIC = 0xCAFEBABE
CPU_TYPE_X86_64 = 0x01000007
MH_KEXT_BUNDLE = 0xB

FORBIDDEN_USERSPACE_PREFIXES = (
    "___cxa_",
    "__Unwind_",
    "___assert_fail",
)
FORBIDDEN_USERSPACE_EXACT = {
    "_malloc",
    "_calloc",
    "_realloc",
    "_free",
    "_printf",
    "_fprintf",
    "_puts",
    "_exit",
    "_abort",
}


def parse_macho_syms(data: bytes, fileoff: int = 0):
    base = 0
    if struct.unpack_from(">I", data, fileoff)[0] == FAT_MAGIC:
        nfat = struct.unpack_from(">I", data, fileoff + 4)[0]
        for idx in range(nfat):
            cputype, _cpusub, foff, _fsz, _align = struct.unpack_from(">IIIII", data, fileoff + 8 + idx * 20)
            if cputype == CPU_TYPE_X86_64:
                fileoff += foff
                base = fileoff
                break
        else:
            raise AssertionError("No x86_64 slice found in Universal binary")

    magic, cputype, _cpusubtype, filetype, ncmds, _sizeofcmds, _flags, _res = struct.unpack_from("<IIIIIIII", data, fileoff)
    assert magic == MH_MAGIC_64, f"Expected MH_MAGIC_64 (0xfeedfacf), got {magic:#x}"
    assert cputype == CPU_TYPE_X86_64, f"Expected CPU_TYPE_X86_64, got {cputype:#x}"

    o = fileoff + 32
    symtab = None
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", data, o)
        if cmd == 0x2:
            symtab = struct.unpack_from("<IIII", data, o + 8)
            break
        o += cmdsize
    assert symtab is not None, "Missing LC_SYMTAB"

    defined, undefined = set(), set()
    symoff, nsyms, stroff, strsize = symtab
    symoff += base
    stroff += base
    for i in range(nsyms):
        n_strx, n_type, _n_sect, _n_desc, _n_value = struct.unpack_from("<IBBHQ", data, symoff + i * 16)
        if n_strx >= strsize:
            continue
        end = data.index(b"\x00", stroff + n_strx)
        name = data[stroff + n_strx : end].decode("utf-8", errors="replace")
        if (n_type & 0x0E) == 0:
            undefined.add(name)
        elif n_type & 0x01:
            defined.add(name)

    return filetype, defined, undefined


def check_kext(kext_path: str, kind: str, lilu_exports: set):
    info_path = os.path.join(kext_path, "Contents", "Info.plist")
    with open(info_path, "rb") as f:
        plist = plistlib.load(f)

    exe_name = plist["CFBundleExecutable"]
    bin_path = os.path.join(kext_path, "Contents", "MacOS", exe_name)
    assert os.path.isfile(bin_path), f"Missing binary: {bin_path}"

    data = open(bin_path, "rb").read()
    filetype, defined, undefined = parse_macho_syms(data)
    assert filetype == MH_KEXT_BUNDLE, f"{kind}: expected MH_KEXT_BUNDLE (0xb), got {filetype:#x}"

    bad = [
        s for s in undefined
        if s in FORBIDDEN_USERSPACE_EXACT or any(s.startswith(p) for p in FORBIDDEN_USERSPACE_PREFIXES)
    ]
    assert not bad, f"{kind}: forbidden userspace symbols found: {bad}"

    if kind == "xhcinudge":
        assert plist["CFBundleIdentifier"] == "local.XhciNudge"
        for req_def in ["__ZN9XhciNudge5startEP9IOService", "__ZN9XhciNudge4stopEP9IOService"]:
            assert req_def in defined, f"XhciNudge missing export {req_def}"
        for req_imp in [
            "_registerPrioritySleepWakeInterest",
            "_thread_call_cancel_wait",
            "_clock_interval_to_deadline",
        ]:
            assert req_imp in undefined, f"XhciNudge missing import {req_imp}"
        print(f"OK: XhciNudge.kext verified (defined={len(defined)}, imports={len(undefined)}, forbidden=0)")

    elif kind == "amds0ixsleep":
        assert plist["CFBundleIdentifier"] == "local.AMDS0ixSleep"
        assert "as.vit9696.Lilu" in plist.get("OSBundleLibraries", {})
        for req_def in [
            "_AMDS0ixSleep_kern_start",
            "_AMDS0ixSleep_kern_stop",
            "__ZN12AMDS0ixSleep5startEP9IOService",
        ]:
            assert req_def in defined, f"AMDS0ixSleep missing export {req_def}"
        for req_imp in [
            "_lilu",
            "_lilu_os_log",
            "__ZN7LiluAPI10onKextLoadEPN13KernelPatcher8KextInfoEmPFvPvRS0_mymES3_",
            "__ZN7LiluAPI13onPatcherLoadEPFvPvR13KernelPatcherES0_",
            "__ZN13KernelPatcher11solveSymbolEmPKc",
            "__ZN13KernelPatcher13routeMultipleEmPNS_12RouteRequestEmymbb",
        ]:
            assert req_imp in undefined, f"AMDS0ixSleep missing import {req_imp}"

        if lilu_exports:
            lilu_imports = {
                s for s in undefined
                if "Lilu" in s or "KernelPatcher" in s or s in {"_lilu", "_lilu_os_log"}
            }
            missing = sorted(s for s in lilu_imports if s not in lilu_exports)
            assert not missing, f"AMDS0ixSleep Lilu imports missing from Lilu.kext: {missing}"
            print(f"OK: AMDS0ixSleep.kext verified against Lilu ({len(lilu_imports)}/{len(lilu_imports)} Lilu symbols matched, forbidden=0)")
        else:
            print(f"OK: AMDS0ixSleep.kext verified (defined={len(defined)}, imports={len(undefined)}, forbidden=0)")
    else:
        raise ValueError(f"Unknown kext kind: {kind}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--xhcinudge", required=True)
    ap.add_argument("--amds0ixsleep", required=True)
    ap.add_argument("--lilu-bin", default="")
    args = ap.parse_args()

    lilu_exports = set()
    if args.lilu_bin:
        _, lilu_exports, _ = parse_macho_syms(open(args.lilu_bin, "rb").read())
        assert len(lilu_exports) > 50, f"Unexpectedly few Lilu exports: {len(lilu_exports)}"

    check_kext(args.xhcinudge, "xhcinudge", lilu_exports)
    check_kext(args.amds0ixsleep, "amds0ixsleep", lilu_exports)


if __name__ == "__main__":
    main()
