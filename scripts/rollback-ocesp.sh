#!/usr/bin/env bash
set -euo pipefail

# Emergency 1-command rollback of OpenCore EFI (OCESP) from Ubuntu without USB.
# Restores EFI/OC from EFI/OC-PRISTINE-BACKUP (default) or the latest
# Linux-side backup under ~/FA507XV-Hackintosh/ocesp-backups/.

if [[ ${EUID} -ne 0 ]]; then
    echo "Please run with sudo: sudo $0 [--from <backup-OC-dir>]" >&2
    exit 1
fi

DEVICE="/dev/disk/by-label/OCESP"
BACKUP_ROOT="/home/${SUDO_USER:-quocanh}/FA507XV-Hackintosh/ocesp-backups"
OCVALIDATE_BIN="/home/${SUDO_USER:-quocanh}/FA507XV-Hackintosh/downloads/OpenCore-1.0.8/Utilities/ocvalidate/ocvalidate.linux"
FROM_DIR=""

while [[ $# -gt 0 ]]; do
    case "$1" in
        --from) FROM_DIR="$2"; shift 2 ;;
        --device) DEVICE="$2"; shift 2 ;;
        *) echo "Unknown flag: $1" >&2; exit 1 ;;
    esac
done

[[ -e "${DEVICE}" ]] || {
    echo "Error: OpenCore EFI device not found: ${DEVICE}" >&2
    exit 1
}

MNT_DIR="$(mktemp -d /mnt/ocesp-rollback.XXXXXX)"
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
PRISTINE_DIR="${MNT_DIR}/EFI/OC-PRISTINE-BACKUP"

if [[ -z "${FROM_DIR}" ]]; then
    if [[ -d "${PRISTINE_DIR}" && -f "${PRISTINE_DIR}/config.plist" ]]; then
        FROM_DIR="${PRISTINE_DIR}"
    else
        LATEST="$(ls -1dt "${BACKUP_ROOT}"/*/OC 2>/dev/null | head -n 1 || true)"
        if [[ -n "${LATEST}" && -f "${LATEST}/config.plist" ]]; then
            FROM_DIR="${LATEST}"
        fi
    fi
fi

if [[ -z "${FROM_DIR}" || ! -f "${FROM_DIR}/config.plist" ]]; then
    echo "Error: No valid OpenCore backup found (checked ${PRISTINE_DIR} and ${BACKUP_ROOT})." >&2
    exit 1
fi

echo "Restoring ${OC_DIR} from ${FROM_DIR}..."
STAGE_NEW="${MNT_DIR}/EFI/OC.restore.tmp"
rm -rf "${STAGE_NEW}"
cp -a "${FROM_DIR}" "${STAGE_NEW}"
rm -rf "${OC_DIR}"
mv "${STAGE_NEW}" "${OC_DIR}"

if [[ -x "${OCVALIDATE_BIN}" ]]; then
    "${OCVALIDATE_BIN}" "${OC_DIR}/config.plist"
fi

sync
echo "Rollback complete! OCESP restored to clean state from ${FROM_DIR}."
