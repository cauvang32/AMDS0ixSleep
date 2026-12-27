#!/usr/bin/env bash
set -euo pipefail

# End-to-end test of scripts/install-to-ocesp.sh and scripts/rollback-ocesp.sh
# using a temporary mock OCESP directory (never touches real hardware).

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"

ESP_DIR_ARG=""
while [[ $# -gt 0 ]]; do
    case "$1" in
        --esp-dir) ESP_DIR_ARG="$2"; shift 2 ;;
        *) echo "Unknown flag: $1" >&2; exit 1 ;;
    esac
done

TMP_ROOT="$(mktemp -d /tmp/amds0ix-ocesp-e2e.XXXXXX)"
trap 'rm -rf "${TMP_ROOT}"' EXIT

MOCK_DIST="${TMP_ROOT}/dist"
if [[ -n "${ESP_DIR_ARG}" ]]; then
    MOCK_ESP="${ESP_DIR_ARG}"
    rm -rf "${MOCK_ESP}/EFI"
else
    MOCK_ESP="${TMP_ROOT}/esp"
fi
MOCK_BACKUPS="${TMP_ROOT}/backups"
MOCK_OC="${MOCK_ESP}/EFI/OC"
MOCK_VALIDATE_OK="${TMP_ROOT}/ocvalidate-ok"
MOCK_VALIDATE_FAIL="${TMP_ROOT}/ocvalidate-fail"

mkdir -p \
    "${MOCK_DIST}/AMDS0ixSleep.kext/Contents/MacOS" \
    "${MOCK_DIST}/AMDS0ixSleep.kext/Contents/_CodeSignature" \
    "${MOCK_DIST}/XhciNudge.kext/Contents/MacOS" \
    "${MOCK_DIST}/XhciNudge.kext/Contents/_CodeSignature" \
    "${MOCK_DIST}/ACPI" \
    "${MOCK_OC}/ACPI" \
    "${MOCK_OC}/Kexts/Lilu.kext/Contents/MacOS" \
    "${MOCK_OC}/Kexts/XhciNudge.kext/Contents/MacOS" \
    "${MOCK_OC}/Kexts/XhciNudge.kext/Contents/_CodeSignature"

printf 'amds0ix-v110' > "${MOCK_DIST}/AMDS0ixSleep.kext/Contents/MacOS/AMDS0ixSleep"
printf 'amds0ix-sig' > "${MOCK_DIST}/AMDS0ixSleep.kext/Contents/_CodeSignature/CodeResources"
cp "${REPO_DIR}/AMDS0ixSleep/Info.plist" "${MOCK_DIST}/AMDS0ixSleep.kext/Contents/Info.plist"
printf 'xhci-v110' > "${MOCK_DIST}/XhciNudge.kext/Contents/MacOS/XhciNudge"
printf 'xhci-sig' > "${MOCK_DIST}/XhciNudge.kext/Contents/_CodeSignature/CodeResources"
cp "${REPO_DIR}/XhciNudge/Info.plist" "${MOCK_DIST}/XhciNudge.kext/Contents/Info.plist"
cp "${REPO_DIR}/ACPI/SSDT-S0ix.aml" "${MOCK_DIST}/ACPI/SSDT-S0ix.aml"
cp "${REPO_DIR}/ACPI/SSDT-FA507XV-Wake.aml" "${MOCK_DIST}/ACPI/SSDT-FA507XV-Wake.aml"
cp "${REPO_DIR}/ACPI/SSDT-ALIBFix.aml" "${MOCK_DIST}/ACPI/SSDT-ALIBFix.aml"

if [[ ${EUID} -eq 0 && -n "${SUDO_USER:-}" ]]; then
    chown -R "${SUDO_USER}:${SUDO_USER}" "${MOCK_DIST}"
fi

# Seed realistic pristine EFI/OC
printf 'old-alib' > "${MOCK_OC}/ACPI/SSDT-ALIBFix.aml"
printf 'old-xhci' > "${MOCK_OC}/Kexts/XhciNudge.kext/Contents/MacOS/XhciNudge"
printf 'old-xhci-sig' > "${MOCK_OC}/Kexts/XhciNudge.kext/Contents/_CodeSignature/CodeResources"
printf 'lilu-bin' > "${MOCK_OC}/Kexts/Lilu.kext/Contents/MacOS/Lilu"

python3 - "${MOCK_OC}/config.plist" << 'PY'
import plistlib
import sys

cfg = {
    "ACPI": {
        "Add": [
            {"Comment": "SSDT-ALIBFix.aml", "Enabled": True, "Path": "SSDT-ALIBFix.aml"},
        ]
    },
    "Kernel": {
        "Add": [
            {"BundlePath": "Lilu.kext", "Enabled": True},
            {"BundlePath": "XhciNudge.kext", "Enabled": False},
        ]
    },
    "Misc": {
        "Debug": 64
    },
    "NVRAM": {
        "Add": {
            "7C436110-AB2A-4BBB-A880-FE41995C9F82": {
                "boot-args": "-v keepsyms=1"
            }
        }
    }
}
with open(sys.argv[1], "wb") as f:
    plistlib.dump(cfg, f, sort_keys=False)
PY

cp "${MOCK_OC}/config.plist" "${TMP_ROOT}/pristine.config.plist"

cat > "${MOCK_VALIDATE_OK}" << 'EOF'
#!/usr/bin/env bash
exit 0
EOF
cat > "${MOCK_VALIDATE_FAIL}" << 'EOF'
#!/usr/bin/env bash
if grep -q bad-v2 "$(dirname "$1")/Kexts/AMDS0ixSleep.kext/Contents/MacOS/AMDS0ixSleep" 2>/dev/null; then
    echo "OCK: mock new issue" >&2
    exit 1
fi
exit 0
EOF
chmod +x "${MOCK_VALIDATE_OK}" "${MOCK_VALIDATE_FAIL}"

echo "=== Case 1: Fresh install onto mock OCESP ==="
"${REPO_DIR}/scripts/install-to-ocesp.sh" \
    --stage full \
    --dist "${MOCK_DIST}" \
    --mount-dir "${MOCK_ESP}" \
    --backup-root "${MOCK_BACKUPS}" \
    --ocvalidate "${MOCK_VALIDATE_OK}"

cmp -s "${MOCK_ESP}/EFI/OC-PRISTINE-BACKUP/config.plist" "${TMP_ROOT}/pristine.config.plist"
cmp -s "${MOCK_OC}/ACPI/SSDT-S0ix.aml" "${REPO_DIR}/ACPI/SSDT-S0ix.aml"
cmp -s "${MOCK_OC}/ACPI/SSDT-FA507XV-Wake.aml" "${REPO_DIR}/ACPI/SSDT-FA507XV-Wake.aml"
cmp -s "${MOCK_OC}/ACPI/SSDT-ALIBFix.aml" "${REPO_DIR}/ACPI/SSDT-ALIBFix.aml"
[[ "$(cat "${MOCK_OC}/Kexts/AMDS0ixSleep.kext/Contents/MacOS/AMDS0ixSleep")" == "amds0ix-v110" ]]
[[ "$(cat "${MOCK_OC}/Kexts/XhciNudge.kext/Contents/MacOS/XhciNudge")" == "xhci-v110" ]]

python3 - "${MOCK_OC}/config.plist" << 'PY'
import plistlib
import sys

with open(sys.argv[1], "rb") as f:
    cfg = plistlib.load(f)

acpi_paths = [e["Path"] for e in cfg["ACPI"]["Add"]]
assert acpi_paths == ["SSDT-ALIBFix.aml", "SSDT-S0ix.aml", "SSDT-FA507XV-Wake.aml"], f"Bad ACPI: {acpi_paths}"

k_paths = [e["BundlePath"] for e in cfg["Kernel"]["Add"]]
assert k_paths == ["Lilu.kext", "AMDS0ixSleep.kext", "XhciNudge.kext"], f"Bad Kernel: {k_paths}"
assert cfg["Kernel"]["Add"][2]["Enabled"] is True

args = cfg["NVRAM"]["Add"]["7C436110-AB2A-4BBB-A880-FE41995C9F82"]["boot-args"].split()
assert "amds0ixdbg=1" in args, f"Missing debug arg: {args}"
assert isinstance(cfg["Misc"]["Debug"], dict) and cfg["Misc"]["Debug"]["Target"] == 0, (
    f"Misc->Debug not repaired: {cfg['Misc']['Debug']}"
)
print("PASS: Case 1 fresh install assertions")
PY

echo "=== Case 2: Idempotent re-install preserves pristine backup & avoids duplicates ==="
"${REPO_DIR}/scripts/install-to-ocesp.sh" \
    --stage full \
    --dist "${MOCK_DIST}" \
    --mount-dir "${MOCK_ESP}" \
    --backup-root "${MOCK_BACKUPS}" \
    --ocvalidate "${MOCK_VALIDATE_OK}"

cmp -s "${MOCK_ESP}/EFI/OC-PRISTINE-BACKUP/config.plist" "${TMP_ROOT}/pristine.config.plist"
python3 - "${MOCK_OC}/config.plist" << 'PY'
import plistlib
import sys

with open(sys.argv[1], "rb") as f:
    cfg = plistlib.load(f)

assert [e["Path"] for e in cfg["ACPI"]["Add"]].count("SSDT-S0ix.aml") == 1
assert [e["Path"] for e in cfg["ACPI"]["Add"]].count("SSDT-FA507XV-Wake.aml") == 1
assert [e["BundlePath"] for e in cfg["Kernel"]["Add"]].count("AMDS0ixSleep.kext") == 1
args = cfg["NVRAM"]["Add"]["7C436110-AB2A-4BBB-A880-FE41995C9F82"]["boot-args"].split()
assert args.count("amds0ixdbg=1") == 1
print("PASS: Case 2 idempotency assertions")
PY

echo "=== Case 3: Automatic rollback on ocvalidate failure ==="
printf 'bad-v2' > "${MOCK_DIST}/AMDS0ixSleep.kext/Contents/MacOS/AMDS0ixSleep"
if "${REPO_DIR}/scripts/install-to-ocesp.sh" \
    --stage full \
    --dist "${MOCK_DIST}" \
    --mount-dir "${MOCK_ESP}" \
    --backup-root "${MOCK_BACKUPS}" \
    --ocvalidate "${MOCK_VALIDATE_FAIL}"; then
    echo "FAIL: expected install-to-ocesp.sh to fail on ocvalidate failure" >&2
    exit 1
fi
[[ "$(cat "${MOCK_OC}/Kexts/AMDS0ixSleep.kext/Contents/MacOS/AMDS0ixSleep")" == "amds0ix-v110" ]]
echo "PASS: Case 3 auto-rollback assertions"

echo "=== Case 3b: Pre-existing ocvalidate issue must NOT block install ==="
MOCK_VALIDATE_PRE="${TMP_ROOT}/ocvalidate-pre"
cat > "${MOCK_VALIDATE_PRE}" << 'EOF'
#!/usr/bin/env bash
echo "OCS: No type match for Debug at 2 index" >&2
exit 1
EOF
chmod +x "${MOCK_VALIDATE_PRE}"
printf 'amds0ix-v110' > "${MOCK_DIST}/AMDS0ixSleep.kext/Contents/MacOS/AMDS0ixSleep"
"${REPO_DIR}/scripts/install-to-ocesp.sh" \
    --stage full \
    --dist "${MOCK_DIST}" \
    --mount-dir "${MOCK_ESP}" \
    --backup-root "${MOCK_BACKUPS}" \
    --ocvalidate "${MOCK_VALIDATE_PRE}"
[[ "$(cat "${MOCK_OC}/Kexts/AMDS0ixSleep.kext/Contents/MacOS/AMDS0ixSleep")" == "amds0ix-v110" ]]
echo "PASS: Case 3b pre-existing issue tolerated"

echo "=== Case 6: default kext stage leaves XhciNudge/ALIB/SSDT-S0ix untouched ==="
"${REPO_DIR}/scripts/rollback-ocesp.sh" --mount-dir "${MOCK_ESP}" --backup-root "${MOCK_BACKUPS}" --ocvalidate "${MOCK_VALIDATE_OK}" >/dev/null
"${REPO_DIR}/scripts/install-to-ocesp.sh" \
    --dist "${MOCK_DIST}" --mount-dir "${MOCK_ESP}" \
    --backup-root "${MOCK_BACKUPS}" --ocvalidate "${MOCK_VALIDATE_OK}" >/dev/null
[[ "$(cat "${MOCK_OC}/Kexts/XhciNudge.kext/Contents/MacOS/XhciNudge")" == "old-xhci" ]]
[[ "$(cat "${MOCK_OC}/ACPI/SSDT-ALIBFix.aml")" == "old-alib" ]]
[[ ! -e "${MOCK_OC}/ACPI/SSDT-S0ix.aml" ]]
[[ ! -e "${MOCK_OC}/ACPI/SSDT-FA507XV-Wake.aml" ]]
[[ -d "${MOCK_OC}/Kexts/AMDS0ixSleep.kext" ]]
python3 - "${MOCK_OC}/config.plist" << 'PY'
import plistlib, sys
cfg = plistlib.load(open(sys.argv[1], "rb"))
assert [e["Path"] for e in cfg["ACPI"]["Add"]] == ["SSDT-ALIBFix.aml"]
x = [e for e in cfg["Kernel"]["Add"] if e["BundlePath"] == "XhciNudge.kext"][0]
assert x["Enabled"] is False
print("PASS: Case 6 kext stage")
PY

echo "=== Case 4: Full emergency rollback via rollback-ocesp.sh ==="
"${REPO_DIR}/scripts/rollback-ocesp.sh" \
    --mount-dir "${MOCK_ESP}" \
    --backup-root "${MOCK_BACKUPS}" \
    --ocvalidate "${MOCK_VALIDATE_OK}"

cmp -s "${MOCK_OC}/config.plist" "${TMP_ROOT}/pristine.config.plist"
[[ "$(cat "${MOCK_OC}/Kexts/XhciNudge.kext/Contents/MacOS/XhciNudge")" == "old-xhci" ]]
[[ "$(cat "${MOCK_OC}/ACPI/SSDT-ALIBFix.aml")" == "old-alib" ]]
[[ ! -e "${MOCK_OC}/Kexts/AMDS0ixSleep.kext" ]]
[[ ! -e "${MOCK_OC}/ACPI/SSDT-S0ix.aml" ]]
[[ ! -e "${MOCK_OC}/ACPI/SSDT-FA507XV-Wake.aml" ]]
echo "PASS: Case 4 full rollback assertions"

echo "=== Case 5: Rollback from Linux-side backup onto ESP ==="
LATEST_LINUX_BACKUP="$(find "${MOCK_BACKUPS}" -mindepth 4 -maxdepth 4 -type d -name AMDS0ixSleep.kext | sort | head -n 1)"
[[ -n "${LATEST_LINUX_BACKUP}" ]]
LATEST_LINUX_BACKUP="${LATEST_LINUX_BACKUP%/Kexts/AMDS0ixSleep.kext}"
[[ -n "${LATEST_LINUX_BACKUP}" ]]
"${REPO_DIR}/scripts/rollback-ocesp.sh" \
    --from "${LATEST_LINUX_BACKUP}" \
    --mount-dir "${MOCK_ESP}" \
    --backup-root "${MOCK_BACKUPS}" \
    --ocvalidate "${MOCK_VALIDATE_OK}"

[[ "$(cat "${MOCK_OC}/Kexts/AMDS0ixSleep.kext/Contents/MacOS/AMDS0ixSleep")" == "amds0ix-v110" ]]
[[ "$(cat "${MOCK_OC}/Kexts/AMDS0ixSleep.kext/Contents/_CodeSignature/CodeResources")" == "amds0ix-sig" ]]
[[ "$(cat "${MOCK_OC}/Kexts/XhciNudge.kext/Contents/MacOS/XhciNudge")" == "xhci-v110" ]]
[[ "$(cat "${MOCK_OC}/Kexts/XhciNudge.kext/Contents/_CodeSignature/CodeResources")" == "xhci-sig" ]]
cmp -s "${MOCK_OC}/ACPI/SSDT-S0ix.aml" "${REPO_DIR}/ACPI/SSDT-S0ix.aml"
cmp -s "${MOCK_OC}/ACPI/SSDT-FA507XV-Wake.aml" "${REPO_DIR}/ACPI/SSDT-FA507XV-Wake.aml"
echo "PASS: Case 5 Linux-backup rollback assertions"
echo "ALL OCESP SCRIPT E2E TESTS PASSED"
