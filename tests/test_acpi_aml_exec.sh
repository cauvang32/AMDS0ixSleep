#!/usr/bin/env bash
set -euo pipefail

# Executes real compiled ACPI AML (SSDT-S0ix.aml + SSDT-ALIBFix.aml) inside
# ACPICA's acpiexec AML virtual machine under BOTH Darwin (_OSI("Darwin")=true)
# and Linux (_OSI("Darwin")=false) personalities.

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"

TMP_DIR="$(mktemp -d /tmp/amds0ix-aml-vm.XXXXXX)"
trap 'rm -rf "${TMP_DIR}"' EXIT

cat > "${TMP_DIR}/MOCK_DSDT.dsl" << 'ASL'
DefinitionBlock ("", "DSDT", 2, "ASUS  ", "FA507XV ", 0x00000001)
{
    Scope (\_SB)
    {
        Device (LID0)
        {
            Name (_HID, "PNP0C0D")
        }

        Device (PWRB)
        {
            Name (_HID, "PNP0C0C")
        }

        Method (XLIB, 2, NotSerialized)
        {
            If (Arg0 == 0x01 && Arg1 == 0x02)
            {
                Return (0xCAFE)
            }
            Return (0xBEEF)
        }
    }
}
ASL

iasl -ve -p "${TMP_DIR}/MOCK_DSDT" "${TMP_DIR}/MOCK_DSDT.dsl"

cp "${REPO_DIR}/ACPI/SSDT-S0ix.aml" "${TMP_DIR}/"
cp "${REPO_DIR}/ACPI/SSDT-FA507XV-Wake.aml" "${TMP_DIR}/"
cp "${REPO_DIR}/ACPI/SSDT-ALIBFix.aml" "${TMP_DIR}/"

DARWIN_OUT="$(acpiexec -b 'osi install Darwin; evaluate \_SB.LPS0; evaluate \_GPE.LXEN; evaluate \_SB.LID0._PRW; evaluate \_SB.LID0.PRW0; evaluate \_SB.PWRB._PRW; evaluate \_SB.PWRB.PRW0; evaluate \_SB.ALIB 1 2; quit' \
    "${TMP_DIR}/MOCK_DSDT.aml" "${TMP_DIR}/SSDT-S0ix.aml" "${TMP_DIR}/SSDT-FA507XV-Wake.aml" "${TMP_DIR}/SSDT-ALIBFix.aml" 2>&1)"
echo "=== acpiexec (Darwin) ==="
echo "${DARWIN_OUT}"

LINUX_OUT="$(acpiexec -b 'osi remove Darwin; evaluate \_SB.LPS0; evaluate \_GPE.LXEN; evaluate \_SB.LID0._PRW; evaluate \_SB.LID0.PRW0; evaluate \_SB.PWRB._PRW; evaluate \_SB.PWRB.PRW0; evaluate \_SB.ALIB 1 2; quit' \
    "${TMP_DIR}/MOCK_DSDT.aml" "${TMP_DIR}/SSDT-S0ix.aml" "${TMP_DIR}/SSDT-FA507XV-Wake.aml" "${TMP_DIR}/SSDT-ALIBFix.aml" 2>&1)"
echo "=== acpiexec (Linux) ==="
echo "${LINUX_OUT}"

python3 - "${DARWIN_OUT}" "${LINUX_OUT}" << 'PY'
import re
import sys

def extract_eval_block(text: str, sym: str) -> str:
    idx = text.find(f"Evaluating {sym}")
    assert idx != -1, f"Missing evaluation block for {sym} in acpiexec output"
    end = text.find("\nEvaluating ", idx + 1)
    return text[idx:] if end == -1 else text[idx:end]

def extract_eval(text: str, sym: str) -> str:
    sub = extract_eval_block(text, sym)
    m = re.search(r"\[Integer\]\s*=\s*(?:0x)?([0-9A-Fa-f]+)", sub)
    assert m, f"Missing integer result for {sym} in:\n{sub}"
    return hex(int(m.group(1), 16))

def assert_prw_pkg(text: str, sym: str) -> None:
    sub = extract_eval_block(text, sym)
    ints = [int(x, 16) for x in re.findall(r"\[Integer\]\s*=\s*(?:0x)?([0-9A-Fa-f]+)", sub)]
    assert ints[:2] == [0x04, 0x03], f"Unexpected {sym} elements {ints} in:\n{sub}"

def assert_disabled_wake_pkg(text: str, sym: str) -> None:
    sub = extract_eval_block(text, sym)
    assert "[Package] Contains 2 Elements:" in sub, f"Expected a two-element _PRW package for {sym} in:\n{sub}"
    assert "[Package] Contains 0 Elements:" in sub, f"Expected an invalid GPE descriptor for {sym} in:\n{sub}"
    ints = [int(x, 16) for x in re.findall(r"\[Integer\]\s*=\s*(?:0x)?([0-9A-Fa-f]+)", sub)]
    assert ints == [0x03], f"Unexpected active GPE descriptor for {sym}: {ints}\n{sub}"

darwin_out, linux_out = sys.argv[1], sys.argv[2]

assert "ACPI Error" not in darwin_out, "ACPI error in Darwin acpiexec run"
assert "ACPI Error" not in linux_out, "ACPI error in Linux acpiexec run"
assert "AE_" not in darwin_out.split("Evaluating ", 1)[1], "AE_ error during Darwin evaluation"
assert "AE_" not in linux_out.split("Evaluating ", 1)[1], "AE_ error during Linux evaluation"

assert extract_eval(darwin_out, r"\_SB.LPS0") == "0x1", "Darwin LPS0 != 1"
assert extract_eval(darwin_out, r"\_GPE.LXEN") == "0x1", "Darwin LXEN != 1"
assert extract_eval(darwin_out, r"\_SB.ALIB") == "0x0", "Darwin ALIB != 0"
assert_prw_pkg(darwin_out, r"\_SB.LID0._PRW")
assert_prw_pkg(darwin_out, r"\_SB.LID0.PRW0")
assert_prw_pkg(darwin_out, r"\_SB.PWRB._PRW")
assert_prw_pkg(darwin_out, r"\_SB.PWRB.PRW0")

assert extract_eval(linux_out, r"\_SB.LPS0") == "0x0", "Linux LPS0 != 0"
assert extract_eval(linux_out, r"\_GPE.LXEN") == "0x0", "Linux LXEN != 0"
assert_disabled_wake_pkg(linux_out, r"\_SB.LID0._PRW")
assert_disabled_wake_pkg(linux_out, r"\_SB.LID0.PRW0")
assert_disabled_wake_pkg(linux_out, r"\_SB.PWRB._PRW")
assert_disabled_wake_pkg(linux_out, r"\_SB.PWRB.PRW0")
assert extract_eval(linux_out, r"\_SB.ALIB") == "0xcafe", "Linux ALIB did not forward to XLIB"

print("PASS: ACPICA acpiexec VM verified Darwin wake GPE behavior and Linux-invalid _PRW GPE descriptors")
PY
