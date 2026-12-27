#!/usr/bin/env python3
"""Pure-Python ACPI AML builder and verifier for SSDT-ALIBFix.aml and SSDT-S0ix.aml."""

import argparse
import os
import shutil
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
STAGE_ALIB = "/home/quocanh/FA507XV-Hackintosh/stage/EFI/OC/ACPI/SSDT-ALIBFix.aml"


def encode_pkg_length(body_len: int) -> bytes:
    """Encode ACPI AML PkgLength (length includes the PkgLength bytes themselves)."""
    if body_len + 1 <= 0x3F:
        return bytes([body_len + 1])
    if body_len + 2 <= 0x0FFF:
        total = body_len + 2
        b0 = 0x40 | (total & 0x0F)
        b1 = (total >> 4) & 0xFF
        return bytes([b0, b1])
    if body_len + 3 <= 0xFFFFF:
        total = body_len + 3
        b0 = 0x80 | (total & 0x0F)
        b1 = (total >> 4) & 0xFF
        b2 = (total >> 12) & 0xFF
        return bytes([b0, b1, b2])
    raise ValueError(f"PkgLength too large: {body_len}")


def wrap_pkg(opcode: int, body: bytes) -> bytes:
    return bytes([opcode]) + encode_pkg_length(len(body)) + body


def build_ssdt(oem_id: bytes, oem_table_id: bytes, oem_rev: int, creator_rev: int, aml_body: bytes) -> bytes:
    assert len(oem_id) == 6
    assert len(oem_table_id) == 8
    total_len = 36 + len(aml_body)
    hdr = struct.pack(
        "<4sIBB6s8sI4sI",
        b"SSDT",
        total_len,
        2,              # Revision 2
        0,              # Checksum placeholder
        oem_id,
        oem_table_id,
        oem_rev,
        b"INTL",
        creator_rev,
    )
    raw = bytearray(hdr + aml_body)
    raw[9] = (-sum(raw)) & 0xFF
    return bytes(raw)


def build_alib_fix() -> bytes:
    # _OSI ("Darwin"): NameSeg("_OSI") + StringPrefix(0x0d) + "Darwin\0"
    osi_darwin = b"_OSI\x0dDarwin\x00"
    # If (_OSI ("Darwin")) { Return (Zero) }
    if_node = wrap_pkg(0xA0, osi_darwin + b"\xa4\x00")
    # Else { Return (\_SB_.XLIB (Arg0, Arg1)) }
    # RootChar(0x5c) DualNamePrefix(0x2e) "_SB_" "XLIB" Arg0(0x68) Arg1(0x69)
    call_xlib = b"\x5c\x2e_SB_XLIB\x68\x69"
    else_node = wrap_pkg(0xA1, b"\xa4" + call_xlib)
    # Method (ALIB, 2, NotSerialized) -> flags = 0x02
    method_body = b"ALIB\x02" + if_node + else_node
    method_node = wrap_pkg(0x14, method_body)
    # Scope (\_SB_)
    scope_node = wrap_pkg(0x10, b"\x5c_SB_" + method_node)
    return build_ssdt(b"NULMTH", b"ALIBFIX ", 2, 0x20260408, scope_node)


def build_s0ix() -> bytes:
    osi_darwin = b"_OSI\x0dDarwin\x00"
    if_lps0 = wrap_pkg(0xA0, osi_darwin + b"\xa4\x01")
    m_lps0 = wrap_pkg(0x14, b"LPS0\x00" + if_lps0 + b"\xa4\x00")
    scope_sb = wrap_pkg(0x10, b"\x5c_SB_" + m_lps0)

    if_lxen = wrap_pkg(0xA0, osi_darwin + b"\xa4\x01")
    m_lxen = wrap_pkg(0x14, b"LXEN\x00" + if_lxen + b"\xa4\x00")
    scope_gpe = wrap_pkg(0x10, b"\x5c_GPE" + m_lxen)

    return build_ssdt(b"AMDS0X", b"S0IX    ", 2, 0x20260408, scope_sb + scope_gpe)


def build_fa507xv_wake() -> bytes:
    osi_darwin = b"_OSI\x0dDarwin\x00"
    pkg = wrap_pkg(0x12, b"\x02\x0a\x04\x0a\x03")
    name_prw0 = b"\x08PRW0" + pkg
    if_node = wrap_pkg(0xA0, osi_darwin + name_prw0)
    scope_lid0 = wrap_pkg(0x10, b"\x5c\x2e_SB_LID0" + if_node)
    scope_pwrb = wrap_pkg(0x10, b"\x5c\x2e_SB_PWRB" + if_node)
    return build_ssdt(b"AMDS0X", b"FA507WAK", 1, 0x20260408, scope_lid0 + scope_pwrb)


# ---- Strict AML structural verifier ----

def read_pkg_length(buf: bytes, off: int):
    lead = buf[off]
    byte_count = (lead >> 6) & 0x3
    if byte_count == 0:
        return lead & 0x3F, off + 1
    length = lead & 0x0F
    for i in range(1, byte_count + 1):
        length |= buf[off + i] << (4 + 8 * (i - 1))
    return length, off + 1 + byte_count


def read_name_path(buf: bytes, off: int):
    prefix = ""
    if buf[off] == 0x5C:
        prefix = "\\"
        off += 1
    elif buf[off] == 0x5E:
        while buf[off] == 0x5E:
            prefix += "^"
            off += 1
    if buf[off] == 0x00:
        return prefix, off + 1
    if buf[off] == 0x2E:
        off += 1
        s1 = buf[off:off+4].decode("ascii")
        s2 = buf[off+4:off+8].decode("ascii")
        return f"{prefix}{s1}.{s2}", off + 8
    if buf[off] == 0x2F:
        count = buf[off + 1]
        off += 2
        segs = [buf[off + 4*i : off + 4*(i+1)].decode("ascii") for i in range(count)]
        return prefix + ".".join(segs), off + 4 * count
    seg = buf[off:off+4].decode("ascii")
    return prefix + seg, off + 4


def verify_aml(raw: bytes, expected_table: str) -> str:
    sig, length, rev, csum, oem_id, oem_tid, oem_rev, cid, crev = struct.unpack_from("<4sIBB6s8sI4sI", raw, 0)
    assert sig == b"SSDT", f"Bad signature: {sig}"
    assert length == len(raw), f"Length mismatch: header {length} != actual {len(raw)}"
    assert (sum(raw) & 0xFF) == 0, f"Bad checksum: sum={sum(raw) & 0xFF}"

    pos = 36
    assert raw[pos] == 0x10, f"Expected ScopeOp 0x10 at {pos}, got {raw[pos]:#x}"
    scope_len, p = read_pkg_length(raw, pos + 1)
    scope_end = pos + 1 + scope_len
    if expected_table in ("ALIB",):
        assert scope_end == len(raw), "Scope PkgLength does not reach EOF"
    scope_name, p = read_name_path(raw, p)
    if expected_table == "WAKE":
        assert scope_name == "\\_SB_.LID0", f"Unexpected first WAKE scope: {scope_name}"
        assert raw[p] == 0xA0, f"Expected IfOp 0xA0 in LID0 scope, got {raw[p]:#x}"
        if_start = p + 1
        if_len, p = read_pkg_length(raw, if_start)
        osi_name, p = read_name_path(raw, p)
        assert osi_name == "_OSI"
        assert raw[p] == 0x0D
        s_end = raw.index(b"\x00", p + 1)
        assert raw[p + 1 : s_end] == b"Darwin"
        p = s_end + 1
        assert raw[p : p + 5] == b"\x08PRW0"
        p += 5
        assert raw[p] == 0x12
        pkg_len, p = read_pkg_length(raw, p + 1)
        assert raw[p : p + 5] == b"\x02\x0a\x04\x0a\x03"
        p += 5
        assert p == if_start + if_len == scope_end
        assert raw[p] == 0x10
        sc2_start = p + 1
        sc2_len, p = read_pkg_length(raw, sc2_start)
        assert sc2_start + sc2_len == len(raw)
        sc2_name, p = read_name_path(raw, p)
        assert sc2_name == "\\_SB_.PWRB", f"Unexpected second WAKE scope: {sc2_name}"
        assert raw[p] == 0xA0
        if2_start = p + 1
        if2_len, p = read_pkg_length(raw, if2_start)
        osi2_name, p = read_name_path(raw, p)
        assert osi2_name == "_OSI"
        assert raw[p] == 0x0D
        s2_end = raw.index(b"\x00", p + 1)
        assert raw[p + 1 : s2_end] == b"Darwin"
        p = s2_end + 1
        assert raw[p : p + 5] == b"\x08PRW0"
        p += 5
        assert raw[p] == 0x12
        pkg2_len, p = read_pkg_length(raw, p + 1)
        assert raw[p : p + 5] == b"\x02\x0a\x04\x0a\x03"
        p += 5
        assert p == if2_start + if2_len == len(raw)
        return (
            f"SSDT FA507WAK (len={length}, csum=0x{csum:02x}): "
            f"Scope(\\_SB_.LID0 & \\_SB_.PWRB) If(_OSI(Darwin))->Name(PRW0,{{0x04,0x03}})"
        )

    assert scope_name == "\\_SB_", f"Unexpected scope: {scope_name}"

    assert raw[p] == 0x14, f"Expected MethodOp 0x14, got {raw[p]:#x}"
    m_start = p + 1
    m_len, p = read_pkg_length(raw, m_start)
    assert m_start + m_len == scope_end, "Method PkgLength mismatch"
    m_name, p = read_name_path(raw, p)
    m_flags = raw[p]
    p += 1

    # Verify If (_OSI ("Darwin"))
    assert raw[p] == 0xA0, f"Expected IfOp 0xA0, got {raw[p]:#x}"
    if_start = p + 1
    if_len, p = read_pkg_length(raw, if_start)
    osi_name, p = read_name_path(raw, p)
    assert osi_name == "_OSI", f"Expected _OSI, got {osi_name}"
    assert raw[p] == 0x0D, f"Expected StringPrefix 0x0d, got {raw[p]:#x}"
    s_end = raw.index(b"\x00", p + 1)
    osi_arg = raw[p + 1 : s_end].decode("ascii")
    assert osi_arg == "Darwin", f"Expected Darwin, got {osi_arg}"
    p = s_end + 1

    if expected_table == "ALIB":
        assert m_name == "ALIB" and m_flags == 0x02
        assert raw[p : p + 2] == b"\xa4\x00", "Expected Return (Zero)"
        p += 2
        assert p == if_start + if_len, "If block boundary mismatch"
        assert raw[p] == 0xA1, "Expected ElseOp 0xA1"
        else_start = p + 1
        else_len, p = read_pkg_length(raw, else_start)
        assert raw[p] == 0xA4, "Expected ReturnOp in Else"
        p += 1
        xlib_name, p = read_name_path(raw, p)
        assert xlib_name == "\\_SB_.XLIB", f"Expected \\_SB_.XLIB, got {xlib_name}"
        assert raw[p : p + 2] == b"\x68\x69", "Expected Arg0 Arg1"
        p += 2
        assert p == else_start + else_len == len(raw)
        desc = f"SSDT ALIBFIX (len={length}, csum=0x{csum:02x}): Scope({scope_name}) Method({m_name}, args={m_flags}) If(_OSI({osi_arg}))->Zero Else->{xlib_name}(Arg0,Arg1)"
    elif expected_table == "LPS0":
        assert m_name == "LPS0" and m_flags == 0x00
        assert raw[p : p + 2] == b"\xa4\x01", "Expected Return (One)"
        p += 2
        assert p == if_start + if_len, "If block boundary mismatch"
        assert raw[p : p + 2] == b"\xa4\x00", "Expected trailing Return (Zero)"
        p += 2
        assert p == scope_end, "Expected first Scope(\\_SB_) to end after LPS0"

        assert raw[p] == 0x10, f"Expected second ScopeOp 0x10 for \\_GPE, got {raw[p]:#x}"
        sc2_start = p + 1
        sc2_len, p = read_pkg_length(raw, sc2_start)
        assert sc2_start + sc2_len == len(raw), "Second Scope PkgLength does not reach EOF"
        sc2_name, p = read_name_path(raw, p)
        assert sc2_name == "\\_GPE", f"Expected \\_GPE, got {sc2_name}"
        assert raw[p] == 0x14, f"Expected MethodOp 0x14 for LXEN, got {raw[p]:#x}"
        m2_start = p + 1
        m2_len, p = read_pkg_length(raw, m2_start)
        assert m2_start + m2_len == len(raw)
        m2_name, p = read_name_path(raw, p)
        assert m2_name == "LXEN" and raw[p] == 0x00
        p += 1
        assert raw[p] == 0xA0
        if2_start = p + 1
        if2_len, p = read_pkg_length(raw, if2_start)
        osi2_name, p = read_name_path(raw, p)
        assert osi2_name == "_OSI" and raw[p] == 0x0D
        s2_end = raw.index(b"\x00", p + 1)
        assert raw[p + 1 : s2_end] == b"Darwin"
        p = s2_end + 1
        assert raw[p : p + 2] == b"\xa4\x01"
        p += 2
        assert p == if2_start + if2_len
        assert raw[p : p + 2] == b"\xa4\x00"
        p += 2
        assert p == len(raw)
        desc = (
            f"SSDT S0IX (len={length}, csum=0x{csum:02x}): "
            f"Scope(\\_SB_.LPS0) + Scope(\\_GPE.LXEN) If(_OSI(Darwin))->One; Return(Zero)"
        )
    else:
        raise ValueError(expected_table)
    return desc


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--verify", action="store_true", help="Verify existing/generated .aml files strictly")
    ap.add_argument("--install-stage", action="store_true", help="Copy SSDT-ALIBFix.aml to stage EFI ACPI dir")
    args = ap.parse_args()

    alib_path = os.path.join(HERE, "SSDT-ALIBFix.aml")
    s0ix_path = os.path.join(HERE, "SSDT-S0ix.aml")
    wake_path = os.path.join(HERE, "SSDT-FA507XV-Wake.aml")

    alib_aml = build_alib_fix()
    s0ix_aml = build_s0ix()
    wake_aml = build_fa507xv_wake()

    if args.verify and os.path.exists(alib_path) and os.path.exists(s0ix_path) and os.path.exists(wake_path):
        with open(alib_path, "rb") as f:
            alib_disk = f.read()
        with open(s0ix_path, "rb") as f:
            s0ix_disk = f.read()
        with open(wake_path, "rb") as f:
            wake_disk = f.read()
        assert alib_disk == alib_aml, "On-disk SSDT-ALIBFix.aml differs from generator output"
        assert s0ix_disk == s0ix_aml, "On-disk SSDT-S0ix.aml differs from generator output"
        assert wake_disk == wake_aml, "On-disk SSDT-FA507XV-Wake.aml differs from generator output"
    else:
        with open(alib_path, "wb") as f:
            f.write(alib_aml)
        with open(s0ix_path, "wb") as f:
            f.write(s0ix_aml)
        with open(wake_path, "wb") as f:
            f.write(wake_aml)

    print("OK:", verify_aml(alib_aml, "ALIB"))
    print("OK:", verify_aml(s0ix_aml, "LPS0"))
    print("OK:", verify_aml(wake_aml, "WAKE"))

    if args.install_stage:
        shutil.copy2(alib_path, STAGE_ALIB)
        print(f"Installed Linux-safe SSDT-ALIBFix.aml -> {STAGE_ALIB}")


if __name__ == "__main__":
    main()
