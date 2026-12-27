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
cp "${REPO_DIR}/ACPI/SSDT-ALIBFix.aml" "${TMP_DIR}/"

DARWIN_OUT="$(acpiexec -b 'osi install Darwin; evaluate \_SB.LPS0; evaluate \_SB.ALIB 1 2; quit' \
    "${TMP_DIR}/MOCK_DSDT.aml" "${TMP_DIR}/SSDT-S0ix.aml" "${TMP_DIR}/SSDT-ALIBFix.aml" 2>&1)"
echo "=== acpiexec (Darwin) ==="
echo "${DARWIN_OUT}"

LINUX_OUT="$(acpiexec -b 'osi remove Darwin; evaluate \_SB.LPS0; evaluate \_SB.ALIB 1 2; quit' \
    "${TMP_DIR}/MOCK_DSDT.aml" "${TMP_DIR}/SSDT-S0ix.aml" "${TMP_DIR}/SSDT-ALIBFix.aml" 2>&1)"
echo "=== acpiexec (Linux) ==="
echo "${LINUX_OUT}"

python3 - "${DARWIN_OUT}" "${LINUX_OUT}" << 'PY'
import re
import sys

def extract_eval(text: str, sym: str) -> str:
    idx = text.find(f"Evaluating {sym}")
    assert idx != -1, f"Missing evaluation block for {sym} in acpiexec output"
    sub = text[idx:idx + 400]
    m = re.search(r"\[Integer\]\s*=\s*(?:0x)?([0-9A-Fa-f]+)", sub)
    assert m, f"Missing integer result for {sym} in:\n{sub}"
    return hex(int(m.group(1), 16))

darwin_out, linux_out = sys.argv[1], sys.argv[2]

assert extract_eval(darwin_out, r"\_SB.LPS0") == "0x1", f"Darwin LPS0 != 1"
assert extract_eval(darwin_out, r"\_SB.ALIB") == "0x0", f"Darwin ALIB != 0"
assert extract_eval(linux_out, r"\_SB.LPS0") == "0x0", f"Linux LPS0 != 0"
assert extract_eval(linux_out, r"\_SB.ALIB") == "0xcafe", f"Linux ALIB did not forward to XLIB"

print("PASS: ACPICA acpiexec VM verified Darwin (LPS0=1, ALIB=0) and Linux (LPS0=0, ALIB->XLIB=0xcafe)")
PY
