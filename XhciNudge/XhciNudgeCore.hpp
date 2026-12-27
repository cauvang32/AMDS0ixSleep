#ifndef XHCI_NUDGE_CORE_HPP
#define XHCI_NUDGE_CORE_HPP

#include <stdint.h>

namespace XhciNudgeCore {

constexpr uint32_t kLapicPhysBase = 0xFEE00000U;
constexpr uint32_t kLapicMask     = 0xFFF00000U;
constexpr uint32_t kMinMsiVector  = 0x20U;

/// Validate xHCI BAR0 length and CAPLENGTH operational-register offset.
/// Returns capLen if valid (0x01..0xFE and BAR0 >= 0x101 bytes), else 0.
inline uint8_t parseOpRegsOffset(uint8_t capLen, uint64_t bar0Len) {
    if (bar0Len < 0x101ULL || capLen == 0U || capLen > 0xFEU) {
        return 0U;
    }
    return capLen;
}

/// Check whether an xHCI controller is powered on (D0), memory-decoded,
/// MSI-enabled, and actively running (USBSTS.HCHalted == 0).
inline bool isXhciRunning(uint16_t vendorId,
                          uint16_t pmcsr,
                          bool hasPmCap,
                          uint16_t pciCmd,
                          uint16_t msiCtrl,
                          uint32_t usbsts) {
    if (vendorId == 0xFFFFU) {
        return false;
    }
    if (hasPmCap && (pmcsr & 0x3U) != 0U) {
        return false;
    }
    if ((pciCmd & 0x2U) == 0U) {
        return false;
    }
    if ((msiCtrl & 0x1U) == 0U) {
        return false;
    }
    if ((usbsts & 0x1U) != 0U) {
        return false;
    }
    return true;
}

/// Validate and decode a 32/64-bit PCI MSI message targeting x86 LAPIC.
inline bool decodeMsiTarget(uint32_t msgAddr,
                            uint16_t msgData,
                            uint8_t *outVector,
                            uint8_t *outApicId) {
    if ((msgAddr & kLapicMask) != kLapicPhysBase) {
        return false;
    }
    const uint8_t vector = static_cast<uint8_t>(msgData & 0xFFU);
    if (vector < kMinMsiVector) {
        return false;
    }
    if (outVector != nullptr) {
        *outVector = vector;
    }
    if (outApicId != nullptr) {
        *outApicId = static_cast<uint8_t>((msgAddr >> 12) & 0xFFU);
    }
    return true;
}

/// Tracks normal (1000 ms) vs post-wake rapid (25 ms for 2000 ms) PCI/MSI rescan cadence.
struct WakeRescanState {
    static constexpr uint32_t kFastRescanIntervalTicks = 25U;
    static constexpr uint32_t kFastRescanWindowTicks   = 2000U;

    bool     sleeping            = false;
    uint32_t tick                = 0U;
    uint32_t fastWindowRemaining = 0U;

    void onWillSleep() {
        sleeping = true;
    }

    bool onWillPowerOn() {
        const bool wasSleeping = sleeping;
        sleeping            = false;
        tick                = 0U;
        fastWindowRemaining = kFastRescanWindowTicks;
        return wasSleeping;
    }

    bool onHasPoweredOn() {
        const bool wasSleeping = sleeping;
        sleeping            = false;
        if (wasSleeping) {
            tick = 0U;
        }
        fastWindowRemaining = kFastRescanWindowTicks;
        return wasSleeping;
    }

    void onWillNotSleep() {
        sleeping = false;
    }

    bool shouldRescan(uint32_t normalTicksPerCheck) {
        const uint32_t safeNormal = (normalTicksPerCheck == 0U) ? 1U : normalTicksPerCheck;
        bool rescan = false;
        if (fastWindowRemaining > 0U) {
            rescan = ((tick % kFastRescanIntervalTicks) == 0U);
            fastWindowRemaining--;
        } else {
            rescan = ((tick % safeNormal) == 0U);
        }
        tick++;
        return rescan;
    }
};

} // namespace XhciNudgeCore

#endif // XHCI_NUDGE_CORE_HPP
