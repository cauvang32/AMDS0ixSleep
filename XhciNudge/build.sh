#!/usr/bin/env bash
set -euo pipefail

if [[ "$(uname -s)" != "Darwin" ]]; then
    echo "Error: XhciNudge.kext must be built on macOS with Xcode + MacKernelSDK (or KDK)." >&2
    exit 1
fi

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DEPS_DIR="${SCRIPT_DIR}/.deps"
MACKERNEL_DIR="${MACKERNEL_SDK:-${DEPS_DIR}/MacKernelSDK}"

mkdir -p "${DEPS_DIR}"

if [[ ! -d "${MACKERNEL_DIR}/Headers" ]]; then
    echo "Cloning Acidanthera MacKernelSDK into ${MACKERNEL_DIR}..."
    git clone --depth 1 https://github.com/acidanthera/MacKernelSDK.git "${MACKERNEL_DIR}"
fi

# Prefer MacKernelSDK headers; optionally supplement with Apple KDK if present
SDK_ROOT=""
EXTRA_INC=()
if [[ -n "${KDK_PATH:-}" && -d "${KDK_PATH}/System/Library/Frameworks/Kernel.framework" ]]; then
    SDK_ROOT="${KDK_PATH}"
    EXTRA_INC+=(-I"${KDK_PATH}/System/Library/Frameworks/Kernel.framework/Headers")
    EXTRA_INC+=(-I"${KDK_PATH}/System/Library/Frameworks/Kernel.framework/PrivateHeaders")
else
    SDK_ROOT="$(xcrun --show-sdk-path)"
fi

LIB_KMOD_DIR="${MACKERNEL_DIR}/Library/x86_64"
LINK_FLAGS=()
if [[ -d "${LIB_KMOD_DIR}" && -f "${LIB_KMOD_DIR}/libkmod.a" ]]; then
    LINK_FLAGS+=(-L"${LIB_KMOD_DIR}")
fi
LINK_FLAGS+=(-lkmodc++ -lkmod -lcc_kext)

OUT_KEXT="${SCRIPT_DIR}/build/XhciNudge.kext"
OBJ_DIR="${SCRIPT_DIR}/build/obj"

rm -rf "${OUT_KEXT}" "${OBJ_DIR}"
mkdir -p "${OUT_KEXT}/Contents/MacOS" "${OBJ_DIR}"

cp "${SCRIPT_DIR}/Info.plist" "${OUT_KEXT}/Contents/Info.plist"

echo "Building XhciNudge.kext (x86_64) using MacKernelSDK: ${MACKERNEL_DIR}"

xcrun clang \
    -arch x86_64 \
    -target x86_64-apple-macos11.0 \
    -mkernel \
    -O2 \
    -fapple-kext \
    -isysroot "${SDK_ROOT}" \
    -I"${MACKERNEL_DIR}/Headers" \
    "${EXTRA_INC[@]+"${EXTRA_INC[@]}"}" \
    -D__KERNEL__ -DKERNEL \
    -c "${SCRIPT_DIR}/kmod_info.c" \
    -o "${OBJ_DIR}/kmod_info.o"

xcrun clang++ \
    -arch x86_64 \
    -target x86_64-apple-macos11.0 \
    -mkernel \
    -O2 \
    -std=c++17 \
    -Wall -Wextra -Werror -Wno-unused-parameter \
    -fno-exceptions \
    -fno-rtti \
    -fapple-kext \
    -isysroot "${SDK_ROOT}" \
    -I"${MACKERNEL_DIR}/Headers" \
    "${EXTRA_INC[@]+"${EXTRA_INC[@]}"}" \
    -D__KERNEL__ -DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE \
    -c "${SCRIPT_DIR}/XhciNudge.cpp" \
    -o "${OBJ_DIR}/XhciNudge.o"

xcrun clang++ \
    -arch x86_64 \
    -target x86_64-apple-macos11.0 \
    -mkernel \
    -nostdlib \
    -isysroot "${SDK_ROOT}" \
    -Xlinker -kext \
    "${OBJ_DIR}/kmod_info.o" \
    "${OBJ_DIR}/XhciNudge.o" \
    "${LINK_FLAGS[@]}" \
    -o "${OUT_KEXT}/Contents/MacOS/XhciNudge"

chmod +x "${OUT_KEXT}/Contents/MacOS/XhciNudge"
codesign --force --sign - --timestamp=none "${OUT_KEXT}"

echo "Built: ${OUT_KEXT}"
