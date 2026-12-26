#!/usr/bin/env bash
set -euo pipefail

# Emergency 1-command rollback of OpenCore EFI (OCESP) from Ubuntu without USB.
# Restores EFI/OC from EFI/OC-PRISTINE-BACKUP (default) or the latest
# Linux-side backup under ~/FA507XV-Hackintosh/ocesp-backups/.
#
# Supports --mount-dir <dir> and --backup-root <dir> for non-root CI mock testing.

DEVICE="/dev/disk/by-label/OCESP"
OWNER_USER="${SUDO_USER:-${USER:-quocanh}}"
BACKUP_ROOT="/home/${OWNER_USER}/FA507XV-Hackintosh/ocesp-backups"
OCVALIDATE_BIN="/home/${OWNER_USER}/FA507XV-Hackintosh/downloads/OpenCore-1.0.8/Utilities/ocvalidate/ocvalidate.linux"
FROM_DIR=""
MOUNT_DIR=""

while [[ $# -gt 0 ]]; do
    case "$1" in
        --from) FROM_DIR="$2"; shift 2 ;;
        --device) DEVICE="$2"; shift 2 ;;
        --ocvalidate) OCVALIDATE_BIN="$2"; shift 2 ;;
        --mount-dir) MOUNT_DIR="$2"; shift 2 ;;
        --backup-root) BACKUP_ROOT="$2"; shift 2 ;;
        *) echo "Unknown flag: $1" >&2; exit 1 ;;
    esac
done

if [[ -z "${MOUNT_DIR}" && ${EUID} -ne 0 ]]; then
    echo "Please run with sudo: sudo $0 [--from <backup-OC-dir>]" >&2
    exit 1
fi

CREATED_TEMP_MOUNT=0
if [[ -z "${MOUNT_DIR}" ]]; then
    [[ -e "${DEVICE}" ]] || {
        echo "Error: OpenCore EFI device not found: ${DEVICE}" >&2
        exit 1
    }
    MOUNT_DIR="$(mktemp -d /mnt/ocesp-rollback.XXXXXX)"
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
PRISTINE_DIR="${MOUNT_DIR}/EFI/OC-PRISTINE-BACKUP"

if [[ -z "${FROM_DIR}" ]]; then
    if [[ -d "${PRISTINE_DIR}" && -f "${PRISTINE_DIR}/config.plist" ]]; then
        FROM_DIR="${PRISTINE_DIR}"
    elif [[ -d "${BACKUP_ROOT}" ]]; then
        LATEST=""
        for candidate in "${BACKUP_ROOT}"/*/OC; do
            if [[ -f "${candidate}/config.plist" ]]; then
                LATEST="${candidate}"
            fi
        done
        if [[ -n "${LATEST}" ]]; then
            FROM_DIR="${LATEST}"
        fi
    fi
fi

if [[ -z "${FROM_DIR}" || ! -f "${FROM_DIR}/config.plist" ]]; then
    echo "Error: No valid OpenCore backup found (checked ${PRISTINE_DIR} and ${BACKUP_ROOT})." >&2
    exit 1
fi

copy_tree_fat_safe() {
    local src="$1"
    local dst="$2"
    mkdir -p "${dst}"
    cp -rL --no-preserve=all "${src}/." "${dst}/"
}

echo "Restoring ${OC_DIR} from ${FROM_DIR}..."
STAGE_NEW="${MOUNT_DIR}/EFI/OC.restore.tmp"
rm -rf "${STAGE_NEW}"
copy_tree_fat_safe "${FROM_DIR}" "${STAGE_NEW}"
rm -rf "${OC_DIR}"
mv "${STAGE_NEW}" "${OC_DIR}"

if [[ -x "${OCVALIDATE_BIN}" ]]; then
    "${OCVALIDATE_BIN}" "${OC_DIR}/config.plist"
fi

if [[ ${CREATED_TEMP_MOUNT} -eq 1 ]]; then
    sync
fi
echo "Rollback complete! OCESP restored to clean state from ${FROM_DIR}."
