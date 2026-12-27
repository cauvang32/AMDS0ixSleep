#!/usr/bin/env bash
set -euo pipefail

if [[ "$(uname -s)" != "Darwin" ]]; then
    echo "Error: AMDS0ixSleep.kext must be built on macOS with Xcode + MacKernelSDK + Lilu." >&2
    exit 1
fi

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DEPS_DIR="${SCRIPT_DIR}/.deps"
MACKERNEL_DIR="${MACKERNEL_SDK:-${DEPS_DIR}/MacKernelSDK}"
LILU_VER="${LILU_VERSION:-1.7.2}"

mkdir -p "${DEPS_DIR}"

if [[ ! -d "${MACKERNEL_DIR}/Headers" ]]; then
    echo "Cloning Acidanthera MacKernelSDK into ${MACKERNEL_DIR}..."
    git clone --depth 1 https://github.com/acidanthera/MacKernelSDK.git "${MACKERNEL_DIR}"
fi

# Resolve Lilu Headers + plugin_start.cpp either from a DEBUG Lilu.kext or Lilu git clone
LILU_INC_FLAGS=()
PLUGIN_START_CPP=""

if [[ -n "${LILU_KEXT:-}" && -d "${LILU_KEXT}/Contents/Resources/Headers" ]]; then
    LILU_INC_FLAGS+=(-I"${LILU_KEXT}/Contents/Resources")
    LILU_INC_FLAGS+=(-I"${LILU_KEXT}/Contents/Resources/Headers")
    PLUGIN_START_CPP="${LILU_KEXT}/Contents/Resources/Library/plugin_start.cpp"
else
    LILU_DIR="${LILU_HEADERS:-${DEPS_DIR}/Lilu}"
    if [[ ! -d "${LILU_DIR}/Lilu/Headers" ]]; then
        echo "Cloning Acidanthera Lilu (${LILU_VER}) into ${LILU_DIR}..."
        git clone --depth 1 --branch "${LILU_VER}" https://github.com/acidanthera/Lilu.git "${LILU_DIR}" || \
            git clone --depth 1 https://github.com/acidanthera/Lilu.git "${LILU_DIR}"
    fi
    LILU_INC_FLAGS+=(-I"${LILU_DIR}/Lilu")
    LILU_INC_FLAGS+=(-I"${LILU_DIR}/Lilu/Headers")
    PLUGIN_START_CPP="$(find "${LILU_DIR}" -name "plugin_start.cpp" -print -quit || true)"
fi

if [[ -z "${PLUGIN_START_CPP}" || ! -f "${PLUGIN_START_CPP}" ]]; then
    echo "Error: plugin_start.cpp not found in Lilu SDK. Provide LILU_KEXT=/path/to/Lilu-DEBUG.kext or LILU_HEADERS=..." >&2
    exit 1
fi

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

OUT_KEXT="${SCRIPT_DIR}/build/AMDS0ixSleep.kext"
OBJ_DIR="${SCRIPT_DIR}/build/obj"

rm -rf "${OUT_KEXT}" "${OBJ_DIR}"
mkdir -p "${OUT_KEXT}/Contents/MacOS" "${OBJ_DIR}"

cp "${SCRIPT_DIR}/Info.plist" "${OUT_KEXT}/Contents/Info.plist"

COMMON_FLAGS=(
    -arch x86_64
    -target x86_64-apple-macos11.0
    -mkernel
    -O2
    -std=c++17
    -Wall -Wextra -Werror -Wno-unused-parameter
    -fno-exceptions
    -fno-rtti
    -fapple-kext
    -fvisibility=hidden
    -isysroot "${SDK_ROOT}"
    -I"${MACKERNEL_DIR}/Headers"
    "${EXTRA_INC[@]+"${EXTRA_INC[@]}"}"
    "${LILU_INC_FLAGS[@]}"
    -D__KERNEL__ -DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE
    -DPRODUCT_NAME=AMDS0ixSleep -DMODULE_VERSION=1.2.0
)

echo "Building AMDS0ixSleep.kext (x86_64) using MacKernelSDK: ${MACKERNEL_DIR}"
echo "Using plugin entry: ${PLUGIN_START_CPP}"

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

xcrun clang++ "${COMMON_FLAGS[@]}" \
    -c "${PLUGIN_START_CPP}" \
    -o "${OBJ_DIR}/plugin_start.o"

xcrun clang++ "${COMMON_FLAGS[@]}" \
    -c "${SCRIPT_DIR}/AMDS0ixSleep.cpp" \
    -o "${OBJ_DIR}/AMDS0ixSleep.o"

xcrun clang++ \
    -arch x86_64 \
    -target x86_64-apple-macos11.0 \
    -mkernel \
    -nostdlib \
    -isysroot "${SDK_ROOT}" \
    -Xlinker -kext \
    -undefined dynamic_lookup \
    "${OBJ_DIR}/kmod_info.o" \
    "${OBJ_DIR}/plugin_start.o" \
    "${OBJ_DIR}/AMDS0ixSleep.o" \
    "${LINK_FLAGS[@]}" \
    -o "${OUT_KEXT}/Contents/MacOS/AMDS0ixSleep"

chmod +x "${OUT_KEXT}/Contents/MacOS/AMDS0ixSleep"
codesign --force --sign - --timestamp=none "${OUT_KEXT}"

echo "Built: ${OUT_KEXT}"
