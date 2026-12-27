#!/usr/bin/env python3
"""Test explicit staging behavior for the generated Linux-safe ACPI table."""

import os
import subprocess
import sys
import tempfile


def main() -> None:
    repo_dir = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    builder = os.path.join(repo_dir, "ACPI", "build_aml.py")

    with tempfile.TemporaryDirectory(prefix="amds0ix-stage-test-") as tmp:
        missing_dir = subprocess.run(
            [sys.executable, builder, "--verify", "--install-stage"],
            capture_output=True,
            text=True,
            check=False,
        )
        assert missing_dir.returncode != 0
        assert "--stage-dir" in missing_dir.stderr

        stage_dir = os.path.join(tmp, "EFI", "OC", "ACPI")
        subprocess.run(
            [
                sys.executable,
                builder,
                "--verify",
                "--install-stage",
                "--stage-dir",
                stage_dir,
            ],
            check=True,
        )
        with open(os.path.join(stage_dir, "SSDT-ALIBFix.aml"), "rb") as staged:
            with open(os.path.join(repo_dir, "ACPI", "SSDT-ALIBFix.aml"), "rb") as source:
                assert staged.read() == source.read()

    print("PASS: ACPI stage install requires and uses an explicit destination")


if __name__ == "__main__":
    main()
