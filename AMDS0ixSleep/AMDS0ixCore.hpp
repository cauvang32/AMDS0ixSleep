#ifndef AMD_S0IX_CORE_HPP
#define AMD_S0IX_CORE_HPP

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

namespace AMDS0ix {

// -----------------------------------------------------------------------------
// AMD Phoenix / Rembrandt / Strix PCI & SMN PMC Mailbox Constants
// Verified on ASUS TUF Gaming A15 FA507XV (Ryzen 9 7940H, 1022:14e8, SMU 76.65.0)
// -----------------------------------------------------------------------------
constexpr uint16_t kVendorAMD            = 0x1022U;
constexpr uint16_t kDevPhoenixRoot       = 0x14E8U; // Ryzen 7040HS / 7940H
constexpr uint16_t kDevRembrandtRoot     = 0x14B5U; // Ryzen 6000
constexpr uint16_t kDevStrixRoot         = 0x1507U; // Ryzen AI 300

constexpr uint8_t  kPciSmnIndexReg       = 0x60U;
constexpr uint8_t  kPciSmnDataReg        = 0x64U;

constexpr uint32_t kSmnPmcBaseLo         = 0x13B102E8U;
constexpr uint32_t kSmnPmcBaseHi         = 0x13B102ECU;
constexpr uint64_t kSmnPmcAddrLoMask     = 0xFFF00000ULL;
constexpr uint64_t kSmnPmcAddrHiMask     = 0x0000FFFFULL;
constexpr uint64_t kPmcMmioOffset        = 0x10000ULL;
constexpr uint32_t kPmcMmioSize          = 0x1000U;

// Phoenix (0x14e8) PMC Mailbox Registers (verified from Linux amd-pmc.ko)
constexpr uint32_t kPhoenixMsgReg        = 0x538U;
constexpr uint32_t kPhoenixRespReg       = 0x980U;
constexpr uint32_t kPhoenixArgReg        = 0x9BCU;

constexpr uint32_t kSmuMsgOsHint         = 0x03U;
constexpr uint32_t kSmuRespOk            = 0x01U;

// AMD C-State & LAPIC MSRs
constexpr uint32_t kMsrApicBase          = 0x0000001BU;
constexpr uint64_t kApicBaseX2Apic       = (1ULL << 10);
constexpr uint32_t kLapicPhysBase        = 0xFEE00000U;
constexpr uint32_t kLapicMapSize         = 0x1000U;
constexpr uint32_t kLapicIrrBase         = 0x200U;
constexpr uint32_t kMsrX2ApicIrrBase     = 0x820U;

constexpr uint32_t kMsrAmdCStateAddr     = 0xC0010073U; // MSRC001_0073 CStateIoBaseAddr
constexpr uint16_t kDefaultCStateBase    = 0x0413U;     // +1=0x414(C2), +2=0x415(C3)
constexpr uint16_t kDefaultPmTmrPort     = 0x0808U;
constexpr uint32_t kPmTmrMask24          = 0x00FFFFFFU;
constexpr uint32_t kPmTmrFastSpinTicks   = 716U;        // ~200 us at 3.579545 MHz

// PM1 Event Status / Enable bits (ACPI Spec Table 4-16 / 4-17)
constexpr uint16_t kPm1TmrSts            = (1U << 0);
constexpr uint16_t kPm1BmSts             = (1U << 4);
constexpr uint16_t kPm1GblSts            = (1U << 5);
constexpr uint16_t kPm1PwrBtnSts         = (1U << 8);
constexpr uint16_t kPm1SlpBtnSts         = (1U << 9);
constexpr uint16_t kPm1RtcSts            = (1U << 10);
constexpr uint16_t kPm1WakSts            = (1U << 15);
constexpr uint16_t kPm1WakeStsMask =
    kPm1PwrBtnSts | kPm1SlpBtnSts | kPm1RtcSts | kPm1WakSts;
constexpr uint16_t kPm1ClearMask =
    kPm1TmrSts | kPm1BmSts | kPm1GblSts | kPm1PwrBtnSts | kPm1SlpBtnSts | kPm1RtcSts | kPm1WakSts;

// -----------------------------------------------------------------------------
// ACPI LPS0 _DSM UUIDs (16-byte ACPI little-endian wire format)
// Matches Linux drivers/acpi/x86/s2idle.c
// -----------------------------------------------------------------------------
// MSFT UUID: 11e00d56-ce64-47ce-837b-1f898f9aa461
inline constexpr uint8_t kUuidMsftLps0[16] = {
    0x56, 0x0D, 0xE0, 0x11,
    0x64, 0xCE,
    0xCE, 0x47,
    0x83, 0x7B,
    0x1F, 0x89, 0x8F, 0x9A, 0xA4, 0x61
};

// AMD UUID: e3f32452-febc-43ce-9039-932122d37721
inline constexpr uint8_t kUuidAmdLps0[16] = {
    0x52, 0x24, 0xF3, 0xE3,
    0xBC, 0xFE,
    0xCE, 0x43,
    0x90, 0x39,
    0x93, 0x21, 0x22, 0xD3, 0x77, 0x21
};

enum MsftLps0Fn : uint32_t {
    kMsftFnMask       = 0,
    kMsftFnDisplayOff = 3,
    kMsftFnDisplayOn  = 4,
    kMsftFnEntry      = 5,
    kMsftFnExit       = 6,
    kMsftFnMsEntry    = 7,
    kMsftFnMsExit     = 8,
};

enum AmdLps0Fn : uint32_t {
    kAmdFnMask       = 0,
    kAmdFnEntry      = 2,
    kAmdFnExit       = 3,
    kAmdFnDisplayOff = 4,
    kAmdFnDisplayOn  = 5,
};

// -----------------------------------------------------------------------------
// ACPICA ACPI_TABLE_FADT Layout Verification
// Verified against AppleACPIPlatform _AcpiGbl_FADT (`[r13+0x2e] == SciInterrupt`)
// -----------------------------------------------------------------------------
#pragma pack(push, 1)
struct AcpiFadtLayout {
    uint8_t  header[36];       // 0x00..0x23: Standard ACPI_TABLE_HEADER
    uint32_t facs;             // 0x24
    uint32_t dsdt;             // 0x28
    uint8_t  model;            // 0x2c
    uint8_t  preferredProfile; // 0x2d
    uint16_t sciInterrupt;     // 0x2e
    uint32_t smiCommand;       // 0x30
    uint8_t  acpiEnable;       // 0x34
    uint8_t  acpiDisable;      // 0x35
    uint8_t  s4BiosRequest;    // 0x36
    uint8_t  pstateControl;    // 0x37
    uint32_t pm1aEventBlock;   // 0x38
    uint32_t pm1bEventBlock;   // 0x3c
    uint32_t pm1aControlBlock; // 0x40
    uint32_t pm1bControlBlock; // 0x44
    uint32_t pm2ControlBlock;  // 0x48
    uint32_t pmTimerBlock;     // 0x4c
    uint32_t gpe0Block;        // 0x50
    uint32_t gpe1Block;        // 0x54
    uint8_t  pm1EventLength;   // 0x58
    uint8_t  pm1ControlLength; // 0x59
    uint8_t  pm2ControlLength; // 0x5a
    uint8_t  pmTimerLength;    // 0x5b
    uint8_t  gpe0BlockLength;  // 0x5c
    uint8_t  gpe1BlockLength;  // 0x5d
    uint8_t  gpe1Base;         // 0x5e
    uint8_t  cstControl;       // 0x5f
};
#pragma pack(pop)

static_assert(offsetof(AcpiFadtLayout, sciInterrupt)    == 0x2E, "FADT sciInterrupt offset mismatch");
static_assert(offsetof(AcpiFadtLayout, pm1aEventBlock)  == 0x38, "FADT pm1aEventBlock offset mismatch");
static_assert(offsetof(AcpiFadtLayout, pm1bEventBlock)  == 0x3C, "FADT pm1bEventBlock offset mismatch");
static_assert(offsetof(AcpiFadtLayout, pmTimerBlock)    == 0x4C, "FADT pmTimerBlock offset mismatch");
static_assert(offsetof(AcpiFadtLayout, gpe0Block)       == 0x50, "FADT gpe0Block offset mismatch");
static_assert(offsetof(AcpiFadtLayout, pm1EventLength)  == 0x58, "FADT pm1EventLength offset mismatch");
static_assert(offsetof(AcpiFadtLayout, gpe0BlockLength) == 0x5C, "FADT gpe0BlockLength offset mismatch");

enum class IdleMode : uint8_t {
    C3    = 0,
    C2    = 1,
    Mwait = 2,
};

struct Config {
    bool     debug      = false;
    bool     noLps0     = false;
    bool     noPmc      = false;
    bool     ecWake     = true;
    IdleMode mode       = IdleMode::C3;
    uint16_t overrideCStatePort = 0;
};

// -----------------------------------------------------------------------------
// Pure Helper Logic (shared between kext and host unit tests)
// -----------------------------------------------------------------------------

/// Compute physical MMIO address of the AMD PMC mailbox from SMN registers 0x13b102e8/ec.
/// Returns 0 if the raw SMN values are missing or all-ones (invalid).
inline uint64_t computePmcMmioPhys(uint32_t smnLo, uint32_t smnHi) {
    if (smnLo == 0xFFFFFFFFU && smnHi == 0xFFFFFFFFU) {
        return 0ULL;
    }
    const uint64_t loPart = static_cast<uint64_t>(smnLo) & kSmnPmcAddrLoMask;
    const uint64_t hiPart = (static_cast<uint64_t>(smnHi) & kSmnPmcAddrHiMask) << 32;
    const uint64_t base = loPart | hiPart;
    if (base == 0ULL) {
        return 0ULL;
    }
    return base + kPmcMmioOffset;
}

/// Remap AppleACPIPlatformExpert sleep types 1, 2, 3, 7 from S3 (3) -> S0 (0)
/// so XNU runs _acpi_idle_kernel (64-bit long mode), while keeping S4/S5 intact.
inline uint32_t remapAcpiSleepState(uint32_t sleepType, uint32_t origState) {
    if (origState == 3U &&
        (sleepType == 1U || sleepType == 2U || sleepType == 3U || sleepType == 7U)) {
        return 0U;
    }
    return origState;
}

/// Compare current LAPIC IRR words [1..7] (vectors 0x20..0xff) against baseline snapshot.
/// Excludes local APIC vectors >= 0xf0 (timer/spurious/error).
/// Returns 0 if no new external IRQ is pending, else non-zero vector index encoding.
inline uint32_t computeIrrDelta(const uint32_t cur[7], const uint32_t snap[7]) {
    for (uint32_t i = 0; i < 7; ++i) {
        uint32_t curWord = cur[i];
        uint32_t snapWord = snap[i];
        if (i == 6) {
            curWord  &= 0x0000FFFFU;
            snapWord &= 0x0000FFFFU;
        }
        const uint32_t diff = curWord & ~snapWord;
        if (diff != 0U) {
            uint32_t bit = 0U;
            while (bit < 32U && ((diff & (1U << bit)) == 0U)) {
                ++bit;
            }
            const uint32_t vector = ((i + 1U) * 32U) + bit;
            return (vector << 24) | ((i + 1U) << 16) | (diff & 0xFFFFU) | ((diff >> 16) & 0xFFFFU);
        }
    }
    return 0U;
}

struct WakeStatus {
    uint16_t pm1Wake   = 0;
    uint32_t gpeWake   = 0;
    uint32_t irrWake   = 0;
    bool     shouldWake = false;
};

inline WakeStatus evaluateWakeStatus(uint16_t pm1Sts, uint32_t gpePending, uint32_t irrDelta) {
    WakeStatus st;
    st.pm1Wake    = static_cast<uint16_t>(pm1Sts & kPm1WakeStsMask);
    st.gpeWake    = gpePending;
    st.irrWake    = irrDelta;
    st.shouldWake = (st.pm1Wake != 0U || st.gpeWake != 0U || st.irrWake != 0U);
    return st;
}

struct IdleEscalationState {
    static constexpr uint32_t kMwaitThreshold = 16U;
    static constexpr uint32_t kAbortThreshold = 64U;

    IdleMode mode        = IdleMode::C3;
    bool     mwaitIbe    = false;
    uint32_t fastSpins   = 0;
    bool     abortedSpin = false;

    explicit IdleEscalationState(IdleMode initialMode, bool hasMwaitIbe)
        : mode(initialMode), mwaitIbe(hasMwaitIbe) {
        if (mode == IdleMode::Mwait && !mwaitIbe) {
            mode = IdleMode::C3;
        }
    }

    /// Record elapsed PM-timer ticks (24-bit) for one idle iteration.
    /// Returns true if the loop should continue waiting, false to abort stuck spin.
    bool recordIteration(uint32_t pmTmrDeltaTicks) {
        if (pmTmrDeltaTicks >= kPmTmrFastSpinTicks) {
            fastSpins = 0;
            return true;
        }

        fastSpins++;
        if (fastSpins == kMwaitThreshold && mode != IdleMode::Mwait && mwaitIbe) {
            mode = IdleMode::Mwait;
            return true;
        }
        if (fastSpins >= kAbortThreshold) {
            abortedSpin = true;
            return false;
        }
        return true;
    }
};

} // namespace AMDS0ix

#endif // AMD_S0IX_CORE_HPP
