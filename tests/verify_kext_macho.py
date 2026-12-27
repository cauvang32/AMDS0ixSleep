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
    segments = []
    sections = {}
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", data, o)
        if cmd == 0x19:  # LC_SEGMENT_64
            segname = data[o + 8 : o + 24].split(b"\x00")[0].decode("latin1")
            vmaddr, vmsize, foff, fsz = struct.unpack_from("<QQQQ", data, o + 24)
            nsects = struct.unpack_from("<I", data, o + 64)[0]
            segments.append((segname, vmaddr, vmsize, foff, fsz))
            so = o + 72
            for _ in range(nsects):
                sectname = data[so : so + 16].split(b"\x00")[0].decode("latin1")
                s_seg = data[so + 16 : so + 32].split(b"\x00")[0].decode("latin1")
                s_addr, s_size = struct.unpack_from("<QQ", data, so + 32)
                s_off = struct.unpack_from("<I", data, so + 48)[0]
                sections[(s_seg, sectname)] = (s_addr, s_size, s_off)
                so += 80
        elif cmd == 0x2:  # LC_SYMTAB
            symtab = struct.unpack_from("<IIII", data, o + 8)
        o += cmdsize
    assert symtab is not None, "Missing LC_SYMTAB"

    defined, undefined, all_defined = set(), set(), {}
    symoff, nsyms, stroff, strsize = symtab
    symoff += base
    stroff += base
    for i in range(nsyms):
        n_strx, n_type, n_sect, _n_desc, n_value = struct.unpack_from("<IBBHQ", data, symoff + i * 16)
        if n_strx >= strsize:
            continue
        end = data.index(b"\x00", stroff + n_strx)
        name = data[stroff + n_strx : end].decode("utf-8", errors="replace")
        if (n_type & 0x0E) == 0:
            undefined.add(name)
        else:
            all_defined[name] = n_value
            if n_type & 0x01:
                defined.add(name)

    def va_to_fileoff(va: int):
        for _segname, vmaddr, _vmsize, foff, fsz in segments:
            if vmaddr <= va < vmaddr + fsz:
                return base + foff + (va - vmaddr)
        return None

    return filetype, defined, undefined, all_defined, sections, va_to_fileoff


def verify_kmod_layout(kind: str, plist: dict, data: bytes, defined: set, all_defined: dict, sections: dict, va_to_fileoff):
    assert "_kmod_info" in defined, f"{kind}: missing exported _kmod_info symbol (kernel will refuse to load kext!)"
    assert ("__DATA", "__mod_init_func") in sections, f"{kind}: missing __DATA,__mod_init_func section"
    _addr, mod_init_sz, _off = sections[("__DATA", "__mod_init_func")]
    assert mod_init_sz >= 8, f"{kind}: empty __DATA,__mod_init_func ({mod_init_sz} bytes)"
    assert "__start" in all_defined and "__stop" in all_defined, f"{kind}: missing __start/__stop libkmod symbols"

    kmod_va = all_defined["_kmod_info"]
    kmod_fo = va_to_fileoff(kmod_va)
    assert kmod_fo is not None and kmod_fo + 196 <= len(data), f"{kind}: invalid _kmod_info VA {kmod_va:#x}"

    # XNU <mach/kmod.h> 64-bit #pragma pack(4) kmod_info_t layout
    info_ver = struct.unpack_from("<I", data, kmod_fo + 8)[0]
    kmod_name = data[kmod_fo + 16 : kmod_fo + 80].split(b"\x00")[0].decode("utf-8", errors="replace")
    kmod_ver = data[kmod_fo + 80 : kmod_fo + 144].split(b"\x00")[0].decode("utf-8", errors="replace")
    start_fn = struct.unpack_from("<Q", data, kmod_fo + 180)[0]
    stop_fn = struct.unpack_from("<Q", data, kmod_fo + 188)[0]

    assert info_ver == 1, f"{kind}: kmod_info.info_version={info_ver}, expected 1"
    assert kmod_name == plist["CFBundleIdentifier"], (
        f"{kind}: kmod_info.name={kmod_name!r} != Info.plist {plist['CFBundleIdentifier']!r}"
    )
    assert kmod_ver == plist["CFBundleVersion"], (
        f"{kind}: kmod_info.version={kmod_ver!r} != Info.plist {plist['CFBundleVersion']!r}"
    )
    assert start_fn != 0 and stop_fn != 0, (
        f"{kind}: kmod_info start/stop pointers cannot be 0 (start={start_fn:#x}, stop={stop_fn:#x})"
    )


def check_kext(kext_path: str, kind: str, lilu_exports: set):
    info_path = os.path.join(kext_path, "Contents", "Info.plist")
    with open(info_path, "rb") as f:
        plist = plistlib.load(f)

    exe_name = plist["CFBundleExecutable"]
    bin_path = os.path.join(kext_path, "Contents", "MacOS", exe_name)
    assert os.path.isfile(bin_path), f"Missing binary: {bin_path}"

    data = open(bin_path, "rb").read()
    filetype, defined, undefined, all_defined, sections, va_to_fileoff = parse_macho_syms(data)
    assert filetype == MH_KEXT_BUNDLE, f"{kind}: expected MH_KEXT_BUNDLE (0xb), got {filetype:#x}"

    verify_kmod_layout(kind, plist, data, defined, all_defined, sections, va_to_fileoff)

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
        personalities = plist.get("IOKitPersonalities", {})
        assert "AMDS0ixPlatformAction" in personalities, "AMDS0ixSleep Info.plist missing AMDS0ixPlatformAction personality"
        assert personalities["AMDS0ixPlatformAction"].get("IOClass") == "AMDS0ixPlatformAction"
        for req_def in [
            "_AMDS0ixSleep_kern_start",
            "_AMDS0ixSleep_kern_stop",
            "__ZN12AMDS0ixSleep5startEP9IOService",
            "__ZN21AMDS0ixPlatformAction5startEP9IOService",
            "__ZN21AMDS0ixPlatformAction20callPlatformFunctionEPK8OSSymbolbPvS3_S3_S3_",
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

        assert "__realmain" in all_defined and "__antimain" in all_defined, (
            "AMDS0ixSleep missing __realmain/__antimain pointers for libkmodc++"
        )
        rm_fo = va_to_fileoff(all_defined["__realmain"])
        am_fo = va_to_fileoff(all_defined["__antimain"])
        assert rm_fo is not None and am_fo is not None, "Invalid __realmain/__antimain VA"
        rm_ptr = struct.unpack_from("<Q", data, rm_fo)[0]
        am_ptr = struct.unpack_from("<Q", data, am_fo)[0]
        assert rm_ptr == all_defined["_AMDS0ixSleep_kern_start"], (
            f"AMDS0ixSleep *__realmain={rm_ptr:#x} != _AMDS0ixSleep_kern_start ({all_defined['_AMDS0ixSleep_kern_start']:#x})"
        )
        assert am_ptr == all_defined["_AMDS0ixSleep_kern_stop"], (
            f"AMDS0ixSleep *__antimain={am_ptr:#x} != _AMDS0ixSleep_kern_stop ({all_defined['_AMDS0ixSleep_kern_stop']:#x})"
        )

        if lilu_exports:
            lilu_imports = {
                s for s in undefined
                if "Lilu" in s or "KernelPatcher" in s or s in {"_lilu", "_lilu_os_log"}
            }
            missing = sorted(s for s in lilu_imports if s not in lilu_exports)
            assert not missing, f"AMDS0ixSleep Lilu imports missing from Lilu.kext: {missing}"
            print(
                f"OK: AMDS0ixSleep.kext verified against Lilu ({len(lilu_imports)}/{len(lilu_imports)} Lilu symbols matched, "
                f"realmain=_AMDS0ixSleep_kern_start, forbidden=0)"
            )
        else:
            print(f"OK: AMDS0ixSleep.kext verified (defined={len(defined)}, imports={len(undefined)}, realmain=_AMDS0ixSleep_kern_start, forbidden=0)")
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
        _, lilu_exports, _, _, _, _ = parse_macho_syms(open(args.lilu_bin, "rb").read())
        assert len(lilu_exports) > 50, f"Unexpectedly few Lilu exports: {len(lilu_exports)}"

    check_kext(args.xhcinudge, "xhcinudge", lilu_exports)
    check_kext(args.amds0ixsleep, "amds0ixsleep", lilu_exports)


if __name__ == "__main__":
    main()
