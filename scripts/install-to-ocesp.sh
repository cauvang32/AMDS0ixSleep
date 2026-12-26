#!/usr/bin/env bash
set -euo pipefail

# Safely installs AMDS0ixSleep.kext, patched XhciNudge.kext, SSDT-S0ix.aml,
# and Linux-safe SSDT-ALIBFix.aml onto the internal OpenCore EFI partition
# (label: OCESP) WITHOUT requiring a USB stick, creating both an on-ESP pristine
# backup (EFI/OC-PRISTINE-BACKUP) and an on-disk timestamped backup first.

if [[ ${EUID} -ne 0 ]]; then
    echo "Please run with sudo: sudo $0 [--dist <dir>]" >&2
    exit 1
fi

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
DIST_DIR="${REPO_DIR}/dist"
DEVICE="/dev/disk/by-label/OCESP"
BACKUP_ROOT="/home/${SUDO_USER:-quocanh}/FA507XV-Hackintosh/ocesp-backups"
OCVALIDATE_BIN="/home/${SUDO_USER:-quocanh}/FA507XV-Hackintosh/downloads/OpenCore-1.0.8/Utilities/ocvalidate/ocvalidate.linux"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --dist) DIST_DIR="$2"; shift 2 ;;
        --device) DEVICE="$2"; shift 2 ;;
        --ocvalidate) OCVALIDATE_BIN="$2"; shift 2 ;;
        *) echo "Unknown flag: $1" >&2; exit 1 ;;
    esac
done

# Support either flat dist/ layout or nested dist/<subdir>
resolve_item() {
    local name="$1"
    if [[ -e "${DIST_DIR}/${name}" ]]; then
        echo "${DIST_DIR}/${name}"
    else
        find "${DIST_DIR}" -maxdepth 3 -name "${name}" -print -quit || true
    fi
}

AMDS0IX_KEXT="$(resolve_item "AMDS0ixSleep.kext")"
XHCI_KEXT="$(resolve_item "XhciNudge.kext")"
SSDT_S0IX="$(resolve_item "SSDT-S0ix.aml")"
SSDT_ALIB="$(resolve_item "SSDT-ALIBFix.aml")"

[[ -d "${AMDS0IX_KEXT}" && -f "${AMDS0IX_KEXT}/Contents/MacOS/AMDS0ixSleep" ]] || {
    echo "Error: compiled AMDS0ixSleep.kext not found in ${DIST_DIR}" >&2
    exit 1
}
[[ -d "${XHCI_KEXT}" && -f "${XHCI_KEXT}/Contents/MacOS/XhciNudge" ]] || {
    echo "Error: compiled XhciNudge.kext not found in ${DIST_DIR}" >&2
    exit 1
}
[[ -f "${SSDT_S0IX}" ]] || SSDT_S0IX="${REPO_DIR}/ACPI/SSDT-S0ix.aml"
[[ -f "${SSDT_ALIB}" ]] || SSDT_ALIB="${REPO_DIR}/ACPI/SSDT-ALIBFix.aml"
[[ -f "${SSDT_S0IX}" && -f "${SSDT_ALIB}" ]] || {
    echo "Error: SSDT-S0ix.aml or SSDT-ALIBFix.aml missing." >&2
    exit 1
}
[[ -e "${DEVICE}" ]] || {
    echo "Error: OpenCore EFI device not found: ${DEVICE}" >&2
    exit 1
}

MNT_DIR="$(mktemp -d /mnt/ocesp-install.XXXXXX)"
cleanup() {
    sync || true
    if mountpoint -q "${MNT_DIR}"; then
        umount "${MNT_DIR}" || true
    fi
    rmdir "${MNT_DIR}" || true
}
trap cleanup EXIT

mount "${DEVICE}" "${MNT_DIR}"
OC_DIR="${MNT_DIR}/EFI/OC"
[[ -f "${OC_DIR}/config.plist" ]] || {
    echo "Error: ${OC_DIR}/config.plist not found on ${DEVICE}" >&2
    exit 1
}

# 1. Create Pristine backup on OCESP (once) + Timestamped backup on Linux drive
PRISTINE_DIR="${MNT_DIR}/EFI/OC-PRISTINE-BACKUP"
if [[ ! -d "${PRISTINE_DIR}" ]]; then
    echo "Creating pristine backup on OCESP: ${PRISTINE_DIR}"
    cp -a "${OC_DIR}" "${PRISTINE_DIR}"
else
    echo "Pristine backup already exists at ${PRISTINE_DIR} (preserved)."
fi

TS="$(date +%Y%m%d-%H%M%S)"
DISK_BACKUP="${BACKUP_ROOT}/${TS}"
mkdir -p "${DISK_BACKUP}"
cp -a "${OC_DIR}" "${DISK_BACKUP}/OC"
if [[ -n "${SUDO_USER:-}" ]]; then
    chown -R "${SUDO_USER}:${SUDO_USER}" "${BACKUP_ROOT}"
fi
echo "Created Linux-side backup: ${DISK_BACKUP}/OC"

rollback_now() {
    echo "Validation failed! Rolling back ${OC_DIR} from ${DISK_BACKUP}/OC..." >&2
    rm -rf "${OC_DIR}"
    cp -a "${DISK_BACKUP}/OC" "${OC_DIR}"
    sync
    exit 1
}

# 2. Install SSDTs and Kexts
cp -f "${SSDT_ALIB}" "${OC_DIR}/ACPI/SSDT-ALIBFix.aml"
cp -f "${SSDT_S0IX}" "${OC_DIR}/ACPI/SSDT-S0ix.aml"

rm -rf "${OC_DIR}/Kexts/XhciNudge.kext" "${OC_DIR}/Kexts/AMDS0ixSleep.kext"
cp -a "${XHCI_KEXT}" "${OC_DIR}/Kexts/XhciNudge.kext"
cp -a "${AMDS0IX_KEXT}" "${OC_DIR}/Kexts/AMDS0ixSleep.kext"

# 3. Update config.plist cleanly via plistlib
python3 - "${OC_DIR}/config.plist" << 'PY'
import plistlib
import sys

cfg_path = sys.argv[1]
with open(cfg_path, "rb") as f:
    cfg = plistlib.load(f)

# ACPI -> Add: add SSDT-S0ix.aml idempotently
acpi_add = cfg["ACPI"]["Add"]
acpi_add = [e for e in acpi_add if e.get("Path") != "SSDT-S0ix.aml"]
acpi_add.append({
    "Comment": "Enable Darwin _SB.LPS0 S0ix deep-idle support",
    "Enabled": True,
    "Path": "SSDT-S0ix.aml",
})
cfg["ACPI"]["Add"] = acpi_add

# Kernel -> Add: place AMDS0ixSleep.kext immediately after Lilu.kext
kernel_add = cfg["Kernel"]["Add"]
kernel_add = [e for e in kernel_add if e.get("BundlePath") != "AMDS0ixSleep.kext"]
new_entry = {
    "Arch": "x86_64",
    "BundlePath": "AMDS0ixSleep.kext",
    "Comment": "AMD Phoenix S0ix (s2idle) + EC sleep/wake (Lilu plugin)",
    "Enabled": True,
    "ExecutablePath": "Contents/MacOS/AMDS0ixSleep",
    "MaxKernel": "",
    "MinKernel": "23.0.0",
    "PlistPath": "Contents/Info.plist",
}
inserted = False
out_list = []
for e in kernel_add:
    if e.get("BundlePath") == "XhciNudge.kext":
        e["Enabled"] = True
    out_list.append(e)
    if e.get("BundlePath") == "Lilu.kext" and not inserted:
        out_list.append(new_entry)
        inserted = True
if not inserted:
    out_list.insert(0, new_entry)
cfg["Kernel"]["Add"] = out_list

# NVRAM -> Add -> boot-args: enable amds0ixdbg=1 on first install unless already set
nvram_guid = "7C436110-AB2A-4BBB-A880-FE41995C9F82"
nvram_add = cfg["NVRAM"]["Add"][nvram_guid]
args = nvram_add.get("boot-args", "").split()
if not any(a.startswith("amds0ixdbg") or a == "-amds0ixdbg" for a in args):
    args.append("amds0ixdbg=1")
nvram_add["boot-args"] = " ".join(args)

with open(cfg_path, "wb") as f:
    plistlib.dump(cfg, f, sort_keys=False)
print("Updated config.plist successfully.")
PY

# 4. Validate modified config.plist before finishing
if [[ -x "${OCVALIDATE_BIN}" ]]; then
    echo "Running ocvalidate: ${OCVALIDATE_BIN}"
    if ! "${OCVALIDATE_BIN}" "${OC_DIR}/config.plist"; then
        rollback_now
    fi
else
    echo "Note: ocvalidate not found at ${OCVALIDATE_BIN}; skipping OpenCore lint."
fi

sync
echo "================================================================="
echo "Installation to OCESP complete!"
echo "If macOS ever fails to boot or sleep:"
echo "  Quickest: At OpenCore picker, press Space / add '-amds0ixoff'"
echo "  Full:     Boot Ubuntu and run: sudo ${SCRIPT_DIR}/rollback-ocesp.sh"
echo "================================================================="
