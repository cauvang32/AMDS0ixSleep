#!/usr/bin/env bash
set -euo pipefail

# Safely installs AMDS0ixSleep.kext, patched XhciNudge.kext, SSDT-S0ix.aml,
# and Linux-safe SSDT-ALIBFix.aml onto the OpenCore EFI partition (label: OCESP)
# WITHOUT requiring a USB stick, creating both an on-ESP pristine backup
# (EFI/OC-PRISTINE-BACKUP) and an on-disk timestamped backup first.
#
# Supports --mount-dir <dir> and --backup-root <dir> for non-root CI mock testing.

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
DIST_DIR="${REPO_DIR}/dist"
DEVICE="/dev/disk/by-label/OCESP"
OWNER_USER="${SUDO_USER:-${USER:-quocanh}}"
BACKUP_ROOT="/home/${OWNER_USER}/FA507XV-Hackintosh/ocesp-backups"
OCVALIDATE_BIN="/home/${OWNER_USER}/FA507XV-Hackintosh/downloads/OpenCore-1.0.8/Utilities/ocvalidate/ocvalidate.linux"
MOUNT_DIR=""
# --stage kext : ONLY AMDS0ixSleep.kext (default; safest, leaves XhciNudge/ALIB untouched)
# --stage ssdt : kext + SSDT-S0ix.aml (deep-idle opt-in)
# --stage full : everything incl. replacing XhciNudge/SSDT-ALIBFix (not recommended)
STAGE="kext"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --stage) STAGE="$2"; shift 2 ;;
        --dist) DIST_DIR="$2"; shift 2 ;;
        --device) DEVICE="$2"; shift 2 ;;
        --ocvalidate) OCVALIDATE_BIN="$2"; shift 2 ;;
        --mount-dir) MOUNT_DIR="$2"; shift 2 ;;
        --backup-root) BACKUP_ROOT="$2"; shift 2 ;;
        *) echo "Unknown flag: $1" >&2; exit 1 ;;
    esac
done

case "${STAGE}" in kext|ssdt|full) ;; *) echo "Bad --stage ${STAGE} (kext|ssdt|full)" >&2; exit 1 ;; esac

if [[ -z "${MOUNT_DIR}" && ${EUID} -ne 0 ]]; then
    echo "Please run with sudo: sudo $0 [--dist <dir>]" >&2
    exit 1
fi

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
SSDT_WAKE="$(resolve_item "SSDT-FA507XV-Wake.aml")"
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
[[ -f "${SSDT_WAKE}" ]] || SSDT_WAKE="${REPO_DIR}/ACPI/SSDT-FA507XV-Wake.aml"
[[ -f "${SSDT_ALIB}" ]] || SSDT_ALIB="${REPO_DIR}/ACPI/SSDT-ALIBFix.aml"
[[ -f "${SSDT_S0IX}" && -f "${SSDT_WAKE}" && -f "${SSDT_ALIB}" ]] || {
    echo "Error: SSDT-S0ix.aml, SSDT-FA507XV-Wake.aml, or SSDT-ALIBFix.aml missing." >&2
    exit 1
}

CREATED_TEMP_MOUNT=0
if [[ -z "${MOUNT_DIR}" ]]; then
    [[ -e "${DEVICE}" ]] || {
        echo "Error: OpenCore EFI device not found: ${DEVICE}" >&2
        exit 1
    }
    MOUNT_DIR="$(mktemp -d /mnt/ocesp-install.XXXXXX)"
    CREATED_TEMP_MOUNT=1
fi

cleanup() {
    if [[ ${CREATED_TEMP_MOUNT} -eq 1 ]]; then
        sync || true
        if mountpoint -q "${MOUNT_DIR}"; then
            umount "${MOUNT_DIR}" || true
        fi
        rmdir "${MOUNT_DIR}" || true
    fi
}
trap cleanup EXIT

if [[ ${CREATED_TEMP_MOUNT} -eq 1 ]]; then
    mount "${DEVICE}" "${MOUNT_DIR}"
fi

OC_DIR="${MOUNT_DIR}/EFI/OC"
[[ -f "${OC_DIR}/config.plist" ]] || {
    echo "Error: ${OC_DIR}/config.plist not found in ${MOUNT_DIR}" >&2
    exit 1
}

copy_tree_fat_safe() {
    local src="$1"
    local dst="$2"
    mkdir -p "${dst}"
    cp -rL --no-preserve=all "${src}/." "${dst}/"
}

# 1. Create Pristine backup on OCESP (once) + Timestamped backup on Linux drive
PRISTINE_DIR="${MOUNT_DIR}/EFI/OC-PRISTINE-BACKUP"
if [[ ! -d "${PRISTINE_DIR}" ]]; then
    echo "Creating pristine backup on OCESP: ${PRISTINE_DIR}"
    copy_tree_fat_safe "${OC_DIR}" "${PRISTINE_DIR}"
else
    echo "Pristine backup already exists at ${PRISTINE_DIR} (preserved)."
fi

TS="$(date +%Y%m%d-%H%M%S)"
mkdir -p "${BACKUP_ROOT}"
DISK_BACKUP="$(mktemp -d "${BACKUP_ROOT}/${TS}.XXXXXX")"
copy_tree_fat_safe "${OC_DIR}" "${DISK_BACKUP}/OC"
if [[ ${EUID} -eq 0 && -n "${SUDO_USER:-}" ]]; then
    chown -R "${SUDO_USER}:${SUDO_USER}" "${BACKUP_ROOT}"
fi
echo "Created Linux-side backup: ${DISK_BACKUP}/OC"

rollback_now() {
    echo "Validation failed! Rolling back ${OC_DIR} from ${DISK_BACKUP}/OC..." >&2
    rm -rf "${OC_DIR}"
    copy_tree_fat_safe "${DISK_BACKUP}/OC" "${OC_DIR}"
    sync || true
    exit 1
}

# Baseline ocvalidate on the ORIGINAL config, so pre-existing issues in the
# user's config are reported but only NEW issues caused by this install roll back.
BASELINE_ISSUES="$(mktemp)"
if [[ -x "${OCVALIDATE_BIN}" ]]; then
    "${OCVALIDATE_BIN}" "${OC_DIR}/config.plist" 2>&1 | grep -E '^OC[A-Z]*:' | sort -u > "${BASELINE_ISSUES}" || true
fi

# 2. Install SSDTs and Kexts
mkdir -p "${OC_DIR}/ACPI" "${OC_DIR}/Kexts"
if [[ "${STAGE}" != "kext" ]]; then
    cp -f --no-preserve=all "${SSDT_S0IX}" "${OC_DIR}/ACPI/SSDT-S0ix.aml"
    cp -f --no-preserve=all "${SSDT_WAKE}" "${OC_DIR}/ACPI/SSDT-FA507XV-Wake.aml"
else
    rm -f "${OC_DIR}/ACPI/SSDT-S0ix.aml" "${OC_DIR}/ACPI/SSDT-FA507XV-Wake.aml"
    echo "Note: --stage kext removed SSDT-S0ix.aml and SSDT-FA507XV-Wake.aml (minimal-surface fallback)."
    echo "      For S0ix deep idle (IOPMDeepIdleSupported=Yes + acpi-wake-s0-gpe), run with: --stage ssdt"
fi
rm -rf "${OC_DIR}/Kexts/AMDS0ixSleep.kext"
copy_tree_fat_safe "${AMDS0IX_KEXT}" "${OC_DIR}/Kexts/AMDS0ixSleep.kext"
if [[ "${STAGE}" == "full" ]]; then
    cp -f --no-preserve=all "${SSDT_ALIB}" "${OC_DIR}/ACPI/SSDT-ALIBFix.aml"
    rm -rf "${OC_DIR}/Kexts/XhciNudge.kext"
    copy_tree_fat_safe "${XHCI_KEXT}" "${OC_DIR}/Kexts/XhciNudge.kext"
else
    OC_XHCI_BIN="${OC_DIR}/Kexts/XhciNudge.kext/Contents/MacOS/XhciNudge"
    PRISTINE_XHCI_KEXT="${PRISTINE_DIR}/Kexts/XhciNudge.kext"
    if [[ -f "${OC_XHCI_BIN}" ]] && ! grep -qa '_kmod_info' "${OC_XHCI_BIN}" && \
       [[ -f "${PRISTINE_XHCI_KEXT}/Contents/MacOS/XhciNudge" ]] && \
       grep -qa '_kmod_info' "${PRISTINE_XHCI_KEXT}/Contents/MacOS/XhciNudge"; then
        echo "Note: healing broken leftover XhciNudge.kext (missing _kmod_info) from ${PRISTINE_XHCI_KEXT}."
        rm -rf "${OC_DIR}/Kexts/XhciNudge.kext"
        copy_tree_fat_safe "${PRISTINE_XHCI_KEXT}" "${OC_DIR}/Kexts/XhciNudge.kext"
    fi
fi

# 3. Update config.plist idempotently via plistlib
python3 - "${OC_DIR}/config.plist" "${STAGE}" << 'PY'
import plistlib
import sys

cfg_path = sys.argv[1]
stage = sys.argv[2]
with open(cfg_path, "rb") as f:
    cfg = plistlib.load(f)

acpi_add = cfg["ACPI"]["Add"]
acpi_add = [e for e in acpi_add if e.get("Path") not in ("SSDT-S0ix.aml", "SSDT-FA507XV-Wake.aml")]
if stage != "kext":
    acpi_add.append({
        "Comment": "Enable Darwin _SB.LPS0 + _GPE.LXEN S0ix deep-idle support",
        "Enabled": True,
        "Path": "SSDT-S0ix.aml",
    })
    acpi_add.append({
        "Comment": "Enable Darwin LID0/PWRB PRW0 GPE 0x04 S0ix wake on FA507XV",
        "Enabled": True,
        "Path": "SSDT-FA507XV-Wake.aml",
    })
cfg["ACPI"]["Add"] = acpi_add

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
        if stage == "full":
            e["Enabled"] = True
    out_list.append(e)
    if e.get("BundlePath") == "Lilu.kext" and not inserted:
        out_list.append(new_entry)
        inserted = True
if not inserted:
    out_list.insert(0, new_entry)
cfg["Kernel"]["Add"] = out_list

nvram_guid = "7C436110-AB2A-4BBB-A880-FE41995C9F82"
nvram_add = cfg["NVRAM"]["Add"][nvram_guid]
args = nvram_add.get("boot-args", "").split()
if not any(a.startswith("amds0ixdbg") or a == "-amds0ixdbg" for a in args):
    args.append("amds0ixdbg=1")
nvram_add["boot-args"] = " ".join(args)

misc = cfg.setdefault("Misc", {})
if not isinstance(misc.get("Debug"), dict):
    misc["Debug"] = {
        "AppleDebug": False,
        "ApplePanic": False,
        "DisableWatchDog": True,
        "DisplayDelay": 0,
        "DisplayLevel": 2147483650,
        "LogModules": "*",
        "SysReport": False,
        "Target": 0,
    }
    print("Note: repaired corrupted Misc -> Debug (was non-dict) into valid OpenCore 1.0.8 Debug dictionary.")

with open(cfg_path, "wb") as f:
    plistlib.dump(cfg, f, sort_keys=False)
print(f"Updated config.plist successfully (stage={stage}).")
PY

# 4. Validate modified config.plist before finishing
if [[ -x "${OCVALIDATE_BIN}" ]]; then
    echo "Running ocvalidate: ${OCVALIDATE_BIN}"
    AFTER_OUT="$(mktemp)"
    AFTER_RC=0
    "${OCVALIDATE_BIN}" "${OC_DIR}/config.plist" > "${AFTER_OUT}" 2>&1 || AFTER_RC=$?
    cat "${AFTER_OUT}"
    NEW_ISSUES="$(grep -E '^OC[A-Z]*:' "${AFTER_OUT}" | sort -u | comm -13 "${BASELINE_ISSUES}" - || true)"
    if [[ ${AFTER_RC} -ne 0 ]]; then
        if [[ -n "${NEW_ISSUES}" || ! -s "${BASELINE_ISSUES}" ]]; then
            echo "ocvalidate found NEW issues:" >&2
            echo "${NEW_ISSUES}" >&2
            rm -f "${AFTER_OUT}" "${BASELINE_ISSUES}"
            rollback_now
        fi
        echo "Note: ocvalidate reports only PRE-EXISTING issues from your original config.plist (not caused by this install):"
        cat "${BASELINE_ISSUES}"
    fi
    rm -f "${AFTER_OUT}" "${BASELINE_ISSUES}"
else
    rm -f "${BASELINE_ISSUES}"
    echo "Note: ocvalidate not found at ${OCVALIDATE_BIN}; skipping OpenCore lint."
fi

if [[ ${CREATED_TEMP_MOUNT} -eq 1 ]]; then
    sync
fi

echo "================================================================="
echo "Installation to OCESP complete! (stage=${STAGE})"
echo "If macOS ever fails to boot or sleep:"
echo "  Quickest: At OpenCore picker, press Space / add '-amds0ixoff'"
echo "  Full:     Boot Ubuntu and run: sudo ${SCRIPT_DIR}/rollback-ocesp.sh"
echo "================================================================="
