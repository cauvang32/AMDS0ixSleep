#!/usr/bin/env python3
"""Negative self-test for verify_kext_macho.py.

Mutates a valid built kext bundle in a temporary directory (without changing
the real bundle) and asserts verify_kext_macho.py rejects missing _kmod_info.
"""

import argparse
import os
import plistlib
import shutil
import subprocess
import sys
import tempfile


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--xhcinudge", required=True)
    ap.add_argument("--amds0ixsleep", required=True)
    ap.add_argument("--lilu-bin", default="")
    args = ap.parse_args()

    verifier = os.path.join(os.path.dirname(os.path.abspath(__file__)), "verify_kext_macho.py")

    with tempfile.TemporaryDirectory(prefix="amds0ix-neg-gate-") as tmp:
        bad_xhci = os.path.join(tmp, "XhciNudge.kext")
        shutil.copytree(args.xhcinudge, bad_xhci)

        plist = plistlib.load(open(os.path.join(bad_xhci, "Contents", "Info.plist"), "rb"))
        bin_path = os.path.join(bad_xhci, "Contents", "MacOS", plist["CFBundleExecutable"])
        raw = bytearray(open(bin_path, "rb").read())

        needle = b"_kmod_info\x00"
        idx = raw.find(needle)
        assert idx != -1, f"Expected {needle!r} in valid {bin_path}"
        raw[idx : idx + len(needle)] = b"_xmod_info\x00"
        open(bin_path, "wb").write(raw)

        cmd = [
            sys.executable,
            verifier,
            "--xhcinudge",
            bad_xhci,
            "--amds0ixsleep",
            args.amds0ixsleep,
        ]
        if args.lilu_bin:
            cmd.extend(["--lilu-bin", args.lilu_bin])

        proc = subprocess.run(cmd, capture_output=True, text=True)
        assert proc.returncode != 0, "Expected verify_kext_macho.py to reject kext missing _kmod_info!"
        combined = proc.stdout + proc.stderr
        assert "_kmod_info" in combined, f"Expected _kmod_info failure message, got:\n{combined}"
        print("PASS: Negative Mach-O gate self-test rejected corrupted _kmod_info kext as expected.")


if __name__ == "__main__":
    main()
