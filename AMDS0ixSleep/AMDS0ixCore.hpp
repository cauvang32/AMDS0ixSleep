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

constexpr uint16_t kDevPhoenixIpu        = 0x1502U;
constexpr uint16_t kDevPhoenixUsb4Nhi    = 0x1668U;
constexpr uint16_t kDevPhoenixAcp        = 0x15E2U;
constexpr uint16_t kDevPhoenixCcp        = 0x15C7U;
constexpr uint16_t kDevPhoenixDummy      = 0x14ECU; // 67:00.0 & 68:00.0 Non-Essential Instrumentation
constexpr uint16_t kDevPhoenixAzalia     = 0x15E3U; // 66:00.6 Ryzen HD Audio (unbound only)
constexpr uint16_t kVendorAMDGraphics    = 0x1002U;
constexpr uint16_t kDevPhoenixIgfx       = 0x15BFU; // 66:00.0 Radeon 780M (opt-in only)
constexpr uint16_t kDevPhoenixHdmiAudio  = 0x1640U;
constexpr uint16_t kVendorNVIDIA         = 0x10DEU;
constexpr uint16_t kDevNvidiaAd107Audio  = 0x22BEU; // 01:00.1 RTX 4060 HDMI Audio (unbound only)

constexpr uint8_t  kPciSmnIndexReg       = 0x60U;
constexpr uint8_t  kPciSmnDataReg        = 0x64U;
constexpr uint8_t  kPciSmnAltIndexReg    = 0xA0U; // NBIO SMN pair used by AmdTable ALIB/A046
constexpr uint8_t  kPciSmnAltDataReg     = 0xA4U;
constexpr uint8_t  kPciNbPmeTurnOffReg   = 0x84U; // 00:00.0 IOC_PME_TURNOFF (SSDT_9 M402)
constexpr uint16_t kDevPhoenixGpp0       = 0x14EDU; // 00:01.1 Phoenix PCIe GPP0 root port

// AMD Phoenix GPP0 (00:01.1) & DXIO PCIe Power Mailbox SMN Registers (SSDT_1 A046 + SSDT_4/9)
constexpr uint32_t kSmnGpp0LcCntl        = 0x11140280U; // PCIE_LC_CNTL (bit 22 cleared by TPV2/M403)
constexpr uint32_t kSmnGpp0LcCntlBit22   = (1U << 22);
constexpr uint32_t kSmnGpp0LcState0      = 0x11140294U; // PCIE_LC_STATE0 ([5:0]: 0x10=L0, 0x1F=L23)
constexpr uint32_t kSmnGpp0LcStateMask   = 0x3FU;
constexpr uint32_t kSmnGpp0LcL0          = 0x10U;
constexpr uint32_t kSmnGpp0LcL23         = 0x1FU;
constexpr uint32_t kSmnDxioMboxCmd       = 0x0C9109C8U; // A160: bit 31 ready, cmd<<8
constexpr uint32_t kSmnDxioMboxArg0      = 0x0C9109CCU; // A161: DXIO start lane (0 for GPP0)
constexpr uint32_t kSmnDxioMboxArg1      = 0x0C9109D0U; // A162: 1=power-up (ALIB 0x13), 2=down (0x12)
constexpr uint32_t kSmnDxioMboxArg2      = 0x0C9109D4U; // A163
constexpr uint32_t kSmnDxioMboxArg3      = 0x0C9109D8U; // A164
constexpr uint32_t kSmnDxioMboxArg4      = 0x0C9109DCU; // A165
constexpr uint32_t kSmnDxioMboxArg5      = 0x0C9109E0U; // A166
constexpr uint32_t kSmnDxioMboxDoorbell  = 0x0C910554U; // A167: write 0xFFFFFFFF to ring
constexpr uint32_t kDxioMboxReadyBit     = 0x80000000U;
constexpr uint32_t kDxioCmdPciePower     = 0x2400U;     // 0x24 << 8 (SSDT_1 A046)
constexpr uint32_t kDxioOpPowerUp        = 0x01U;       // ALIB(0x13, 0x09)
constexpr uint32_t kDxioOpPowerDown      = 0x02U;       // ALIB(0x12, 0x09)

constexpr uint32_t kSmnPmcBaseLo         = 0x13B102E8U;
constexpr uint32_t kSmnPmcBaseHi         = 0x13B102ECU;
constexpr uint64_t kSmnPmcAddrLoMask     = 0xFFF00000ULL;
constexpr uint64_t kSmnPmcAddrHiMask     = 0x0000FFFFULL;
constexpr uint64_t kPmcMmioOffset        = 0x10000ULL;
constexpr uint32_t kPmcMmioSize          = 0x1000U;

// FCH SSC S0i3 Residency Registers (verified from Linux amd/pmc/pmc.h)
constexpr uint64_t kFchSscPagePhys       = 0xFED81000ULL;
constexpr uint32_t kFchSscMapSize        = 0x1000U;
constexpr uint32_t kFchS0i3EntryTimeLo   = 0x0130U; // FCH_BASE_PHY_ADDR_LOW (0xFED81100) + 0x30
constexpr uint32_t kFchS0i3EntryTimeHi   = 0x0134U;
constexpr uint32_t kFchS0i3ExitTimeLo    = 0x0138U;
constexpr uint32_t kFchS0i3ExitTimeHi    = 0x013CU;
constexpr uint64_t kFchS0i3ClkMhz        = 48ULL;

// AMD FCH AMDI0030 GPIO MMIO Offsets inside 0xFED81000..0xFED81FFF
constexpr uint32_t kAmdGpioBaseOff       = 0x0500U; // 0xFED81500: Pin 0 control (PWRB + LID0)
constexpr uint32_t kAmdGpioPin0Off       = 0x0500U; // Pin 0: PWRB + LID0 (Edge, ActiveHigh)
constexpr uint32_t kAmdGpioPin54Idx      = 54U;
constexpr uint32_t kAmdGpioPin54Off      = 0x0500U + (kAmdGpioPin54Idx * 4U); // 0x05D8: MP2C + PWRB
constexpr uint32_t kAmdGpioPin40Idx      = 40U;                               // 0x28: FA507XV dGPU PERST# (REST)
constexpr uint32_t kAmdGpioPin40Off      = 0x0500U + (kAmdGpioPin40Idx * 4U); // 0x05A0 (0xFED815A0)
constexpr uint32_t kAmdGpioPin154Idx     = 154U;                              // 0x9A: FA507XV dGPU PWOK (read-only)
constexpr uint32_t kAmdGpioPin154Off     = 0x0500U + (kAmdGpioPin154Idx * 4U); // 0x0768 (0xFED81768)
constexpr uint32_t kAmdGpioOutValBit     = (1U << 22);                        // OUTPUT_VALUE
constexpr uint32_t kAmdGpioOutEnBit      = (1U << 23);                        // OUTPUT_ENABLE
constexpr uint32_t kAmdGpioOutMask       = kAmdGpioOutValBit | kAmdGpioOutEnBit;
constexpr uint32_t kAmdGpioMasterOff     = 0x05FCU; // 0xFED815FC: WAKE_INT_MASTER_REG (index 63)
constexpr uint32_t kAmdGpioMasterEoiBit  = (1U << 29); // EOI_MASK
constexpr uint32_t kAmdGpioWakeSts0Off   = 0x07F8U; // 0xFED817F8: WAKE_INT_STATUS_REG0 (Pin 0 = bit 0)
constexpr uint32_t kAmdGpioWakeSts1Off   = 0x07FCU; // 0xFED817FC: WAKE_INT_STATUS_REG1 (Pin 54 = bit 22)
constexpr uint32_t kAmdGpioTrigMask      = (7U << 8);          // ACTIVE_LEVEL[10:9] + LEVEL_TRIG[8]
constexpr uint32_t kAmdGpioTrigLevelBit  = (1U << 8);          // 0=Edge, 1=Level
constexpr uint32_t kAmdGpioTrigActiveLow = (1U << 9);          // bits 10:9 = 01 (Active-Low)
constexpr uint32_t kAmdGpioTrigActiveBoth= (2U << 9);          // bits 10:9 = 10 (Both edges)
constexpr uint32_t kAmdGpioTrigEdgeHigh  = 0U;                 // Edge, ActiveHigh
constexpr uint32_t kAmdGpioTrigEdgeLow   = kAmdGpioTrigActiveLow;                      // 0x200: Edge, ActiveLow
constexpr uint32_t kAmdGpioTrigLevelLow  = kAmdGpioTrigLevelBit | kAmdGpioTrigActiveLow; // 0x300: Level, ActiveLow
constexpr uint32_t kAmdGpioPinStsBit     = (1U << 16);         // PIN_STS (1 = pin currently HIGH)
constexpr uint32_t kAmdGpioIntEnBit      = (1U << 11);
constexpr uint32_t kAmdGpioIntMaskBit    = (1U << 12); // 1 = unmasked
constexpr uint32_t kAmdGpioWakeS0i3Bit   = (1U << 13);
constexpr uint32_t kAmdGpioIntStsBit     = (1U << 28); // W1C
constexpr uint32_t kAmdGpioWakeStsBit    = (1U << 29); // W1C
constexpr uint32_t kAmdGpioStsMask       = kAmdGpioIntStsBit | kAmdGpioWakeStsBit;
constexpr uint32_t kAmdGpioWakeArmBits   = kAmdGpioIntEnBit | kAmdGpioIntMaskBit | kAmdGpioWakeS0i3Bit;
constexpr uint32_t kGpioWakeSrcPin0      = (1U << 0);
constexpr uint32_t kGpioWakeSrcPin54     = (1U << 1);

// PCI Power Management Control/Status (PMCSR) bits
constexpr uint16_t kPciPmcsrStateMask    = 0x0003U;
constexpr uint16_t kPciPmcsrD3Hot        = 0x0003U;
constexpr uint16_t kPciPmcsrNoSoftRst    = 0x0008U;
constexpr uint16_t kPciPmcsrPmeEn        = 0x0100U;
constexpr uint16_t kPciPmcsrPmeSts       = 0x8000U;
constexpr uint8_t  kPciCapIdPm           = 0x01U;
constexpr uint8_t  kPciCapIdPcie         = 0x10U;
constexpr uint16_t kPciCmdBusMaster      = 0x0004U;
constexpr uint16_t kPciCmdEnableAll      = 0x0007U; // IO + MEM + Bus Master
constexpr uint32_t kPciExpDevCapFlr      = (1U << 28);
constexpr uint16_t kPciExpDevCtlFlr      = 0x8000U;
constexpr uint16_t kPciExpDevStaCed      = 0x0001U; // Correctable Error Detected (W1C)
constexpr uint16_t kPciExpDevStaTrp      = 0x0020U;
constexpr uint16_t kPciExpLinkStaSpeedMask = 0x000FU;
constexpr uint16_t kPciExpLinkStaDllla   = 0x2000U; // Data Link Layer Link Active
constexpr uint16_t kPciExpSlotCtlMaskHp  = 0xEFD7U; // Clear PDCE(3), HPIE(5), DLLSCE(12) (SSDT_4)
constexpr uint16_t kPciExpSlotStaPdc     = 0x0008U; // Presence Detect Changed (W1C)
constexpr uint16_t kPciCfgAddrPort       = 0x0CF8U;
constexpr uint16_t kPciCfgDataPort       = 0x0CFCU;
constexpr uint16_t kPciVendorCrs         = 0x0001U;

// Phoenix (0x14e8) PMC Mailbox & Idlemask Registers (verified from Linux amd-pmc.ko)
constexpr uint32_t kPhoenixMsgReg        = 0x538U;
constexpr uint32_t kPhoenixRespReg       = 0x980U;
constexpr uint32_t kPhoenixArgReg        = 0x9BCU;
constexpr uint32_t kPhoenixIdlemaskReg   = 0x0D14U; // 0x14e8 / 0x14b5
constexpr uint32_t kStrixMsgReg          = 0x938U; // 1Ah M20H/M60H
constexpr uint32_t kStrixIdlemaskReg     = 0x0F14U; // 0x1507

inline bool isSupportedPmcRootDevice(uint16_t deviceId) {
    return deviceId == kDevPhoenixRoot ||
           deviceId == kDevRembrandtRoot ||
           deviceId == kDevStrixRoot;
}

inline uint32_t pmcMessageRegisterForDevice(uint16_t deviceId) {
    return deviceId == kDevStrixRoot ? kStrixMsgReg : kPhoenixMsgReg;
}

inline bool areS0ixPrerequisitesReady(bool cpuReady, bool wakeSourcesReady,
                                      bool pmHaltHookReady, bool acpiHooksReady,
                                      bool apParkingRequired, bool apHaltStateReady,
                                      bool noPmc, bool pmcMapped,
                                      bool noLps0, bool pepFound) {
    return cpuReady && wakeSourcesReady && pmHaltHookReady && acpiHooksReady &&
           (!apParkingRequired || apHaltStateReady) &&
           (noPmc || pmcMapped) && (noLps0 || pepFound);
}

// SMU Mailbox Command IDs (verified from Linux amd-pmc.ko)
constexpr uint32_t kSmuMsgGetSmuVersion      = 0x02U;
constexpr uint32_t kSmuMsgOsHint             = 0x03U;
constexpr uint32_t kSmuMsgLogGetDramAddrHi   = 0x04U;
constexpr uint32_t kSmuMsgLogGetDramAddrLo   = 0x05U;
constexpr uint32_t kSmuMsgLogStart           = 0x06U;
constexpr uint32_t kSmuMsgLogReset           = 0x07U;
constexpr uint32_t kSmuMsgLogDumpData        = 0x08U;
constexpr uint32_t kSmuMsgGetSupConstraints  = 0x09U;
constexpr uint32_t kSmuRespOk                = 0x01U;

constexpr uint32_t kSmuMetricsSize           = 0x250U; // 592 bytes
constexpr uint32_t kSmuDramMapSize           = 0x1000U;

// AMD C-State, LAPIC, EC & HPET Constants
constexpr uint32_t kMsrApicBase          = 0x0000001BU;
constexpr uint64_t kApicBaseX2Apic       = (1ULL << 10);
constexpr uint32_t kLapicPhysBase        = 0xFEE00000U;
constexpr uint32_t kLapicMapSize         = 0x1000U;
constexpr uint32_t kLapicIrrBase         = 0x200U;
constexpr uint32_t kMsrX2ApicIrrBase     = 0x820U;
constexpr uint8_t  kLapicPmVecOffset     = 0x07U; // _pmKextRegister slot 7 -> 0xD0 + 0x07 = 0xD7 on Tahoe
constexpr uint8_t  kDefaultLapicPmVec    = 0xD7U;

constexpr uint32_t kMaxCpus              = 64U;
constexpr uint32_t kWakeRunning          = 0xAABBCCDDU;
constexpr uint32_t kWakeWaiting          = 0xFFFFFFFFU;
constexpr uint32_t kWakeGo               = 0x31412718U;
constexpr uint32_t kWakeOff              = 0xDEAD0FF0U;

constexpr uint32_t kMsrAmdCStateAddr     = 0xC0010073U; // MSRC001_0073 CStateIoBaseAddr
constexpr uint32_t kMsrAmdPc6En          = 0xC0010292U; // MSRC001_0292 bit 32 = PC6En
constexpr uint64_t kAmdPc6EnBit          = (1ULL << 32);
constexpr uint16_t kDefaultCStateBase    = 0x0413U;     // +1=0x414(C2), +2=0x415(C3)
constexpr uint16_t kDefaultPmTmrPort     = 0x0808U;
constexpr uint32_t kPmTmrMask24          = 0x00FFFFFFU;
constexpr uint64_t kPmTmrFreqHz          = 3579545ULL;  // 3.579545 MHz ACPI PM timer
constexpr uint32_t kPmTmrFastSpinTicks   = 716U;        // ~200 us at 3.579545 MHz
constexpr uint32_t kMaxTestWakeMs        = 60000U;      // Max opt-in Stage 1 self-exit timeout (60s)
constexpr uint32_t kPmSleepTypeDeepIdle  = 7U;          // IOPMSystemSleepType == Deep Idle (S0ix)

// AMD MONITORX / MWAITX (CPUID Fn8000_0001_ECX[29])
constexpr uint32_t kCpuidExtMwaitxBit    = (1U << 29);
constexpr uint32_t kMwaitxEcxIntAndTimer = 0x03U;       // bit 0: break on IRQ (IF=0), bit 1: EBX timer
constexpr uint32_t kMwaitxSliceMs        = 50U;         // 50 ms bounded MWAITX wait slice
constexpr uint64_t kDefaultTscFreqHz     = 4000000000ULL;
constexpr uint64_t kMinTscFreqHz         = 500000000ULL;
constexpr uint64_t kMaxTscFreqHz         = 8000000000ULL;

constexpr uint16_t kEcDataPort           = 0x0062U;
constexpr uint16_t kEcCmdPort            = 0x0066U;
constexpr uint8_t  kEcQueryCmd           = 0x84U;
constexpr uint8_t  kEcObfBit             = (1U << 0);
constexpr uint8_t  kEcIbfBit             = (1U << 1);
constexpr uint8_t  kEcSciEvtBit          = (1U << 5);

constexpr uint64_t kHpetPhysBase         = 0xFED00000ULL;
constexpr uint32_t kHpetMapSize          = 0x1000U;

// I/O APIC MMIO & Wake Routing Constants (AMD Phoenix FCH)
constexpr uint32_t kIoapicPhysBase       = 0xFEC00000U;
constexpr uint32_t kIoapicMapSize        = 0x1000U;
constexpr uint32_t kIoapicRegVer         = 0x01U;
constexpr uint32_t kIoapicRedTblBase     = 0x10U;
constexpr uint32_t kIoapicRteMaskBit      = (1U << 16);
constexpr uint32_t kIoapicRtePolarityLow  = (1U << 13); // 1 = Active-Low
constexpr uint32_t kIoapicRteLevelTrig    = (1U << 15); // 1 = Level-Triggered
constexpr uint32_t kIoapicRteLevelLowMask = kIoapicRteLevelTrig | kIoapicRtePolarityLow; // 0xA000
constexpr uint32_t kAmdGpioIrq            = 7U;         // pinctrl_amd (AMDI0030)

// Opt-in extended CMOS (ports 0x72/0x73, 0x80..0xFF) stage trace markers
enum TraceStage : uint8_t {
    kTraceNone              = 0x00,
    kTraceBoot              = 0xA0,
    kTraceSleepAction       = 0xA1,
    kTraceD3Entered         = 0xA2,
    kTraceDsmDispOff        = 0xA3,
    kTraceDsmEntered        = 0xA4,
    kTraceSleepPlatform     = 0xA5,
    kTraceHaltEnter         = 0xA6,
    kTraceSmuLogStart       = 0xA7,
    kTraceSmuHintOn         = 0xA8,
    kTraceIdleFirstWake     = 0xA9,
    kTraceWakeLoopExit      = 0xAA,
    kTraceSmuHintOff        = 0xAB,
    kTraceSleepPlatformExit = 0xAC,
    kTraceWakeAction        = 0xAD,
    kTraceDsmExited         = 0xAE,
    kTracePublished         = 0xAF,
};

// PM1 Event Status / Enable bits (ACPI Spec Table 4-16 / 4-17)
constexpr uint16_t kPm1TmrSts            = (1U << 0);
constexpr uint16_t kPm1TmrEn             = (1U << 0);
constexpr uint16_t kPm1BmSts             = (1U << 4);
constexpr uint16_t kPm1GblSts            = (1U << 5);
constexpr uint16_t kPm1PwrBtnSts         = (1U << 8);
constexpr uint16_t kPm1SlpBtnSts         = (1U << 9);
constexpr uint16_t kPm1RtcSts            = (1U << 10);
constexpr uint16_t kPm1RtcEn             = (1U << 10);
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
    kMsftFnMask          = 0,
    kMsftFnDisplayOff    = 3,
    kMsftFnDisplayOn     = 4,
    kMsftFnEntry         = 5,
    kMsftFnExit          = 6,
    kMsftFnMsEntry       = 7,
    kMsftFnMsExit        = 8,
    kMsftFnTurnOnDisplay = 9,
};

enum AmdLps0Fn : uint32_t {
    kAmdFnMask       = 0,
    kAmdFnEntry      = 2,
    kAmdFnExit       = 3,
    kAmdFnDisplayOff = 4,
    kAmdFnDisplayOn  = 5,
};

enum class Lps0DsmVendor : uint8_t {
    Amd,
    Microsoft,
};

struct Lps0DsmCall {
    Lps0DsmVendor vendor;
    uint8_t function;
};

inline constexpr Lps0DsmCall kLps0ExitSequence[] = {
    { Lps0DsmVendor::Amd,       static_cast<uint8_t>(kAmdFnExit) },
    { Lps0DsmVendor::Microsoft, static_cast<uint8_t>(kMsftFnExit) },
    { Lps0DsmVendor::Microsoft, static_cast<uint8_t>(kMsftFnTurnOnDisplay) },
    { Lps0DsmVendor::Microsoft, static_cast<uint8_t>(kMsftFnMsExit) },
    { Lps0DsmVendor::Microsoft, static_cast<uint8_t>(kMsftFnDisplayOn) },
    { Lps0DsmVendor::Amd,       static_cast<uint8_t>(kAmdFnDisplayOn) },
};

struct Lps0RevSelection {
    uint32_t mask = 0;
    uint32_t rev  = 0;
};

/// Prefer rev 2 whenever it exposes requiredFnBit (e.g. AMD rev 2 -> 0x3F vs rev 0 -> 0x03 on FA507XV).
inline Lps0RevSelection selectLps0DsmRevision(uint32_t maskRev0,
                                              uint32_t maskRev2,
                                              uint32_t requiredFnBit) {
    if ((maskRev2 & requiredFnBit) != 0U &&
        ((maskRev0 & requiredFnBit) == 0U || maskRev2 > maskRev0)) {
        return { maskRev2, 2U };
    }
    if (maskRev0 != 0U) {
        return { maskRev0, 0U };
    }
    if (maskRev2 != 0U) {
        return { maskRev2, 2U };
    }
    return { 0U, 0U };
}

constexpr uint32_t kAsusWmiMethodDsts       = 0x53545344U; // 'DSTS'
constexpr uint32_t kAsusWmiMethodDevs       = 0x53564544U; // 'DEVS'
constexpr uint32_t kAsusWmiDevIdKbdBacklight = 0x00050021U;

struct KbdBacklightSuspendPlan {
    bool     shouldTurnOff = false;
    uint32_t restoreLevel  = 0;
};

/// Decode ATKD DSTS(0x00050021) raw brightness value; turn off only if > 0 and valid.
inline KbdBacklightSuspendPlan computeKbdBacklightSuspend(uint32_t dstsRaw) {
    if (dstsRaw == 0xFFFFFFFEU || dstsRaw == 0xFFFFFFFFU) {
        return { false, 0U };
    }
    const uint32_t level = dstsRaw & 0x7FU;
    if (level == 0U) {
        return { false, 0U };
    }
    return { true, 0x80U | level };
}

// -----------------------------------------------------------------------------
// ACPICA ACPI_TABLE_FADT & AMD SMU Metrics Table Layouts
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
    uint16_t c2Latency;        // 0x60
    uint16_t c3Latency;        // 0x62
    uint16_t flushSize;        // 0x64
    uint16_t flushStride;      // 0x66
    uint8_t  dutyOffset;       // 0x68
    uint8_t  dutyWidth;        // 0x69
    uint8_t  dayAlarm;         // 0x6a
    uint8_t  monthAlarm;       // 0x6b
    uint8_t  century;          // 0x6c
    uint16_t bootFlags;        // 0x6d
    uint8_t  reserved2;        // 0x6f
    uint32_t flags;            // 0x70 (bit 8 = TMR_VAL_EXT / 32-bit PM_TMR)
};

constexpr uint32_t kFadtFlagTmrValExt = (1U << 8);

// Mirrors Linux struct smu_metrics (0x250 = 592 bytes) populated by SMU_MSG_LOG_DUMP_DATA
struct SmuMetricsTable {
    uint32_t tableVersion;                  // 0x000
    uint32_t hintCount;                     // 0x004
    uint32_t s0i3LastEntryStatus;           // 0x008
    uint32_t timeInS0i2;                    // 0x00c
    uint64_t timeEnteringS0i3LastUs;        // 0x010
    uint64_t timeEnteringS0i3TotalUs;       // 0x018
    uint64_t timeToResumeLastUs;            // 0x020
    uint64_t timeToResumeTotalUs;           // 0x028
    uint64_t timeInS0i3LastUs;              // 0x030
    uint64_t timeInS0i3TotalUs;             // 0x038
    uint64_t timeInSwDripsLastUs;           // 0x040
    uint64_t timeInSwDripsTotalUs;          // 0x048
    uint64_t timeConditionNotMetLastUs[32]; // 0x050..0x14f
    uint64_t timeConditionNotMetTotalUs[32];// 0x150..0x24f
};
#pragma pack(pop)

static_assert(offsetof(AcpiFadtLayout, sciInterrupt)    == 0x2E, "FADT sciInterrupt offset mismatch");
static_assert(offsetof(AcpiFadtLayout, pm1aEventBlock)  == 0x38, "FADT pm1aEventBlock offset mismatch");
static_assert(offsetof(AcpiFadtLayout, pm1bEventBlock)  == 0x3C, "FADT pm1bEventBlock offset mismatch");
static_assert(offsetof(AcpiFadtLayout, pmTimerBlock)    == 0x4C, "FADT pmTimerBlock offset mismatch");
static_assert(offsetof(AcpiFadtLayout, gpe0Block)       == 0x50, "FADT gpe0Block offset mismatch");
static_assert(offsetof(AcpiFadtLayout, pm1EventLength)  == 0x58, "FADT pm1EventLength offset mismatch");
static_assert(offsetof(AcpiFadtLayout, gpe0BlockLength) == 0x5C, "FADT gpe0BlockLength offset mismatch");
static_assert(offsetof(AcpiFadtLayout, flags)           == 0x70, "FADT flags offset mismatch");

static_assert(sizeof(SmuMetricsTable) == kSmuMetricsSize, "SmuMetricsTable size mismatch");
static_assert(offsetof(SmuMetricsTable, tableVersion) == 0x00, "SmuMetricsTable tableVersion mismatch");
static_assert(offsetof(SmuMetricsTable, hintCount) == 0x04, "SmuMetricsTable hintCount mismatch");
static_assert(offsetof(SmuMetricsTable, s0i3LastEntryStatus) == 0x08, "SmuMetricsTable s0i3LastEntryStatus mismatch");
static_assert(offsetof(SmuMetricsTable, timeEnteringS0i3LastUs) == 0x10, "SmuMetricsTable timeEnteringS0i3LastUs mismatch");
static_assert(offsetof(SmuMetricsTable, timeToResumeLastUs) == 0x20, "SmuMetricsTable timeToResumeLastUs mismatch");
static_assert(offsetof(SmuMetricsTable, timeInS0i3LastUs) == 0x30, "SmuMetricsTable timeInS0i3LastUs mismatch");
static_assert(offsetof(SmuMetricsTable, timeInSwDripsLastUs) == 0x40, "SmuMetricsTable timeInSwDripsLastUs mismatch");
static_assert(offsetof(SmuMetricsTable, timeConditionNotMetLastUs) == 0x50, "SmuMetricsTable timeConditionNotMetLastUs mismatch");
static_assert(offsetof(SmuMetricsTable, timeConditionNotMetTotalUs) == 0x150, "SmuMetricsTable timeConditionNotMetTotalUs mismatch");

struct IpBlockInfo {
    const char *name;
    uint32_t    bitMask;
};

// Phoenix / Family 19h Model 74h IP Block Map (matches Linux soc15_ip_blk, amd_ps_cpu_info)
inline constexpr IpBlockInfo kPhoenixIpBlocks[22] = {
    { "DISPLAY", (1U << 0)  },
    { "CPU",     (1U << 1)  },
    { "GFX",     (1U << 2)  },
    { "VDD",     (1U << 3)  },
    { "ACP",     (1U << 4)  },
    { "VCN",     (1U << 5)  },
    { "ISP",     (1U << 6)  },
    { "NBIO",    (1U << 7)  },
    { "DF",      (1U << 8)  },
    { "USB3_0",  (1U << 9)  },
    { "USB3_1",  (1U << 10) },
    { "LAPIC",   (1U << 11) },
    { "USB3_2",  (1U << 12) },
    { "USB3_3",  (1U << 13) },
    { "USB3_4",  (1U << 14) },
    { "USB4_0",  (1U << 15) },
    { "USB4_1",  (1U << 16) },
    { "MPM",     (1U << 17) },
    { "JPEG",    (1U << 18) },
    { "IPU",     (1U << 19) },
    { "UMSCH",   (1U << 20) },
    { "VPE",     (1U << 21) },
};

enum class IdleMode : uint8_t {
    C3    = 0,
    C2    = 1,
    Mwait = 2,
};

enum class NvGpuPmMode : uint8_t {
    Off      = 0, // Read-only telemetry of NVIDIA dGPU PCIe PMCSR/CMD/VID (default)
    D3Hot    = 1, // Put 01:00.0 (+ sibling 01:00.1) in D3hot during S0ix, restore D0 before NVRM resume
    D3HotFlr = 2, // D3hot during S0ix + D0 + PCIe Function Level Reset (FLR) before IOPCIFamily/NVRM resume
    Perst    = 3, // D3hot + GPP0 L2/L3 + DXIO down + FCH GPIO 40 PERST# pulse + L0 retrain (no PWEN cut)
};

struct Config {
    bool     debug      = false;
    bool     noLps0     = false;
    bool     noPmc      = false;
    bool     noMetrics  = false; // amds0ix_nometrics=1 disables DRAM metrics readback
    bool     ecWake     = true;  // GPE 0x4 (EC0/Lid) wake
    bool     gpioWake   = true;  // amds0ix_gpio_wake=0 disables AMDI0030 Pin 0/54 + IRQ 7 wake
    bool     apC3       = true;  // amds0ix_apc3=0 disables AP C3/CC6 parking during sleep
    bool     d3Unbound  = true;  // amds0ix_d3unbound=0 disables D3hot for driverless PCI endpoints
    bool     rtcWake    = false; // Bag-safe default: ignore PM1 RTC DarkWake alarms
    bool     strictWake = false; // amds0ix_strict_wake=1: ignore IRR device wakes (PM1+GPE+GPIO only)
    bool     tmrWake    = false; // amds0ix_tmr_wake=1: opt-in ~2.34s PM1 timer rollover SCI diagnostic wake
    bool     pmReg      = true;  // amds0ix_pmreg=0 falls back to Lilu _pmCPUHalt hook instead of pmKextRegister(102)
    bool     kbdBl      = true;  // amds0ix_kbdbl=0 disables ATKD 0x00050021 keyboard backlight sleep/wake toggle
    bool     ecDrain    = true;  // amds0ix_ec_drain=0 disables draining pending EC 0x66 SCI_EVT before BSP halt
    bool     pc6        = true;  // amds0ix_pc6=0 disables MSR 0xC0010292 bit 32 PC6 check before CC6 halt
    bool     hpetFix    = true;  // amds0ix_hpet_fix=0 disables stopped HPET comparator standing-match clear
    bool     d3Igfx     = false; // amds0ix_d3igpu=1 opts in transitioning unbound Radeon 780M (1002:15bf) to D3hot
    bool     d3NvidiaAudio = false; // amds0ix_d3nvaudio=1 opts in D3hot for unbound 10de:22be (01:00.1)
    bool     userInput  = true;  // amds0ix_userinput=0 disables deferred DarkWake->FullWake reportUserInput()
    uint32_t testMs     = 0;     // amds0ix_test_ms=<1..60000> opt-in Stage 1 PM_TMR self-exit (0 = OFF)
    NvGpuPmMode nvGpuPm = NvGpuPmMode::Off; // amds0ix_nvgpu_pm=off|d3hot|flr|perst (0|1|2|3; default 0)
    IdleMode mode       = IdleMode::C3;
    uint16_t overrideCStatePort = 0;
    uint8_t  traceIndex = 0;     // amds0ix_trace=0x80..0xFF (0 = disabled)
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

/// Validate the shared DRAM physical address returned by SMU_MSG_LOG_GETDRAM_ADDR_LO/HI.
/// Rejects null, sentinel all-ones, low real-mode addresses (<1 MiB), and >1 TiB addresses.
inline uint64_t validateSmuDramPhys(uint32_t lo, uint32_t hi) {
    if (lo == 0xFFFFFFFFU && hi == 0xFFFFFFFFU) {
        return 0ULL;
    }
    const uint64_t addr = (static_cast<uint64_t>(hi) << 32) | static_cast<uint64_t>(lo);
    if (addr < 0x100000ULL || addr >= 0x10000000000ULL) {
        return 0ULL;
    }
    return addr;
}

/// Compute hardware S0i3 residency (microseconds) from FCH SSC 48 MHz entry/exit counters.
inline uint64_t computeFchS0i3ResidencyUs(uint32_t entryLo, uint32_t entryHi,
                                           uint32_t exitLo, uint32_t exitHi) {
    if ((entryLo == 0xFFFFFFFFU && entryHi == 0xFFFFFFFFU) ||
        (exitLo == 0xFFFFFFFFU && exitHi == 0xFFFFFFFFU)) {
        return 0ULL;
    }
    const uint64_t entry = (static_cast<uint64_t>(entryHi) << 32) | static_cast<uint64_t>(entryLo);
    const uint64_t exit  = (static_cast<uint64_t>(exitHi) << 32) | static_cast<uint64_t>(exitLo);
    if (exit <= entry) {
        return 0ULL;
    }
    return (exit - entry) / kFchS0i3ClkMhz;
}

/// Decide whether a driverless PCI endpoint should be transitioned to D3hot during S0ix.
/// Excludes memory controllers, bridges/root ports, system peripherals (IOMMU),
/// and bound displays/GPUs (unless unbound Radeon 780M opt-in is explicitly enabled).
/// AD107 HDMI Audio (10de:22be at 01:00.1) shares a physical slot with RTX 4060 (01:00.0),
/// so it is gated behind allowUnboundNvidiaAudio=true to avoid racing NVRM suspend.
inline bool shouldPutUnboundPciInD3(uint32_t classCode24,
                                    uint16_t vendorId,
                                    uint16_t deviceId,
                                    bool hasClient,
                                    bool hasPmCap,
                                    bool allowUnboundIgfx = false,
                                    bool allowUnboundNvidiaAudio = false) {
    if (hasClient || !hasPmCap || vendorId == 0x0000U || vendorId == 0xFFFFU) {
        return false;
    }
    const uint8_t baseClass = static_cast<uint8_t>((classCode24 >> 16) & 0xFFU);
    if (baseClass == 0x05U || baseClass == 0x06U || baseClass == 0x08U) {
        return false;
    }
    if (baseClass == 0x03U) {
        return allowUnboundIgfx &&
               vendorId == kVendorAMDGraphics &&
               deviceId == kDevPhoenixIgfx;
    }
    const bool knownAmdDevice =
        vendorId == kVendorAMD &&
        (deviceId == kDevPhoenixIpu ||
         deviceId == kDevPhoenixUsb4Nhi ||
         deviceId == kDevPhoenixAcp ||
         deviceId == kDevPhoenixCcp ||
         deviceId == kDevPhoenixDummy ||
         deviceId == kDevPhoenixAzalia);
    const bool knownAmdGraphicsAudio =
        vendorId == kVendorAMDGraphics && deviceId == kDevPhoenixHdmiAudio;
    const bool knownNvidiaAudio =
        allowUnboundNvidiaAudio &&
        vendorId == kVendorNVIDIA && deviceId == kDevNvidiaAd107Audio;
    return knownAmdDevice || knownAmdGraphicsAudio || knownNvidiaAudio;
}

/// Replace the PMCSR power state without replaying its write-one-to-clear PME_Status bit.
inline uint16_t computePmcsrForState(uint16_t origPmcsr, uint16_t state) {
    return static_cast<uint16_t>(
        (origPmcsr & ~(kPciPmcsrStateMask | kPciPmcsrPmeSts)) |
        (state & kPciPmcsrStateMask));
}

/// Compute PMCSR value to enter D3hot with PME disabled and stale PME_Status W1C cleared.
inline uint16_t computeD3HotPmcsr(uint16_t origPmcsr) {
    return static_cast<uint16_t>(
        (origPmcsr & ~(kPciPmcsrStateMask | kPciPmcsrPmeEn)) | kPciPmcsrD3Hot | kPciPmcsrPmeSts);
}

/// Compute PMCSR value to restore original power state/PME_En without triggering W1C PME_Status.
inline uint16_t computeRestorePmcsr(uint16_t origPmcsr) {
    return computePmcsrForState(origPmcsr, origPmcsr);
}

/// Build legacy Type 1 PCI configuration address (0xCF8) for standard 0x00..0xFF space.
inline uint32_t makePciCfgAddr(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t reg) {
    return 0x80000000U |
           (static_cast<uint32_t>(bus) << 16) |
           (static_cast<uint32_t>(dev & 0x1FU) << 11) |
           (static_cast<uint32_t>(fn & 0x07U) << 8) |
           (static_cast<uint32_t>(reg & 0xFCU));
}

/// Match a discrete NVIDIA display controller (Vendor 0x10DE, PCI base class 0x03).
inline bool isNvidiaGpuPciDevice(uint32_t classCode24, uint16_t vendorId) {
    return vendorId == kVendorNVIDIA && (((classCode24 >> 16) & 0xFFU) == 0x03U);
}

/// Parse amds0ix_nvgpu_pm=<off|0|d3hot|1|flr|2|perst|3>. Unknown values safely default to Off.
inline NvGpuPmMode parseNvGpuPmMode(const char *str) {
    if (str == nullptr || str[0] == '\0') {
        return NvGpuPmMode::Off;
    }
    if ((str[0] == '1' && str[1] == '\0') ||
        (str[0] == 'd' && str[1] == '3' && str[2] == 'h' && str[3] == 'o' && str[4] == 't' && str[5] == '\0')) {
        return NvGpuPmMode::D3Hot;
    }
    if ((str[0] == '2' && str[1] == '\0') ||
        (str[0] == 'f' && str[1] == 'l' && str[2] == 'r' && str[3] == '\0') ||
        (str[0] == 'd' && str[1] == '3' && str[2] == 'h' && str[3] == 'o' && str[4] == 't' &&
         str[5] == '+' && str[6] == 'f' && str[7] == 'l' && str[8] == 'r' && str[9] == '\0')) {
        return NvGpuPmMode::D3HotFlr;
    }
    if ((str[0] == '3' && str[1] == '\0') ||
        (str[0] == 'p' && str[1] == 'e' && str[2] == 'r' && str[3] == 's' && str[4] == 't' && str[5] == '\0') ||
        (str[0] == 'd' && str[1] == '3' && str[2] == 'h' && str[3] == 'o' && str[4] == 't' &&
         str[5] == '+' && str[6] == 'p' && str[7] == 'e' && str[8] == 'r' && str[9] == 's' &&
         str[10] == 't' && str[11] == '\0')) {
        return NvGpuPmMode::Perst;
    }
    return NvGpuPmMode::Off;
}

inline const char *nvGpuPmModeName(NvGpuPmMode mode) {
    switch (mode) {
        case NvGpuPmMode::D3Hot:    return "d3hot";
        case NvGpuPmMode::D3HotFlr: return "flr";
        case NvGpuPmMode::Perst:    return "perst";
        case NvGpuPmMode::Off:
        default:                    return "off";
    }
}

/// Match AMD Phoenix GPP0 (00:01.1, 1022:14ed) root port before using FA507XV PERST#/DXIO lane 0.
inline bool isPhoenixGpp0RootPort(uint16_t vid, uint16_t did, uint8_t bus, uint8_t slot, uint8_t func) {
    return vid == kVendorAMD && did == kDevPhoenixGpp0 && bus == 0U && slot == 1U && func == 1U;
}

/// Verify FCH GPIO 40 (PERST#) is mapped and currently deasserted HIGH before pulsing it LOW.
inline bool isAmdGpioPerstSafeToPulse(uint32_t gpioReg) {
    return gpioReg != 0xFFFFFFFFU && gpioReg != 0U && (gpioReg & kAmdGpioPinStsBit) != 0U;
}

/// Compute FCH GPIO register with OUTPUT_ENABLE=1 and OUTPUT_VALUE=(high ? 1 : 0) (matches SSDT_9 M010).
inline uint32_t computeAmdGpioOutputVal(uint32_t origReg, bool high) {
    return (origReg & ~kAmdGpioOutMask) | kAmdGpioOutEnBit | (high ? kAmdGpioOutValBit : 0U);
}

/// Compute 00:00.0 reg 0x84 base word for PME_Turn_Off targeting root port (rpSlot, rpFunc) (SSDT_9 M402).
inline uint32_t computePmeTurnOffBase(uint32_t origReg84, uint8_t rpSlot, uint8_t rpFunc) {
    const uint32_t bdfBits = (static_cast<uint32_t>(rpSlot & 0x1FU) << 19) |
                             (static_cast<uint32_t>(rpFunc & 0x07U) << 16);
    return (origReg84 & 0xFF00FCFFU) | bdfBits;
}

/// Check PCIe Link Status (speed >= Gen1 + DLLLA) and SMN PCIE_LC_STATE0 == L0 (0x10).
inline bool isPcieLinkUpL0(uint16_t linkSta, uint32_t lcState0) {
    return ((linkSta & kPciExpLinkStaSpeedMask) >= 1U) &&
           ((linkSta & kPciExpLinkStaDllla) != 0U) &&
           ((lcState0 & kSmnGpp0LcStateMask) == kSmnGpp0LcL0);
}

inline bool isPciFlrSupported(uint32_t pcieDevCap) {
    return (pcieDevCap & kPciExpDevCapFlr) != 0U;
}

inline uint16_t clearPciCmdBusMaster(uint16_t cmd) {
    return static_cast<uint16_t>(cmd & ~kPciCmdBusMaster);
}

inline uint16_t computeFlrDevCtl(uint16_t devCtl) {
    return static_cast<uint16_t>(devCtl | kPciExpDevCtlFlr);
}

inline bool isPciVendorReadyAfterReset(uint16_t vid, uint16_t expectedVid) {
    return vid == expectedVid && vid != 0xFFFFU && vid != kPciVendorCrs && vid != 0x0000U;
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

struct AmdGpioPinUpdate {
    bool     valid         = false;
    uint32_t armVal        = 0;
    uint32_t restoreW1cVal = 0;
};

/// Choose AMDI0030 Pin 0 trigger/polarity without clobbering active-low boot polarity.
/// Live FA507XV boot logs show GpioPin0Boot = 0x08150b00 (LEVEL_TRIG=1, ACTIVE_LEVEL=01,
/// PIN_STS=1 pull-up high). Forcing EdgeHigh misses button presses (falling edge).
inline uint32_t selectAmdGpioPin0Trigger(uint32_t origReg) {
    if (origReg == 0xFFFFFFFFU) {
        return kAmdGpioTrigEdgeLow;
    }
    const uint32_t activeLvl = origReg & (3U << 9);
    if (activeLvl == kAmdGpioTrigActiveLow || (origReg & kAmdGpioPinStsBit) != 0U) {
        return kAmdGpioTrigEdgeLow;
    }
    if (activeLvl == kAmdGpioTrigActiveBoth) {
        return kAmdGpioTrigActiveBoth;
    }
    return kAmdGpioTrigEdgeHigh;
}

/// Compute AMDI0030 GPIO pin control register values to arm S0i3/IRQ wake with explicit
/// trigger/polarity (Pin 0 preserves Active-Low via selectAmdGpioPin0Trigger, Pin 54 EdgeLow),
/// and to W1C-clear any latched INT_STS/WAKE_STS bits when restoring origReg on wake.
inline AmdGpioPinUpdate computeAmdGpioPinWake(uint32_t origReg, uint32_t triggerBits) {
    if (origReg == 0xFFFFFFFFU) {
        return { false, origReg, origReg };
    }
    const uint32_t armVal =
        (origReg & ~kAmdGpioTrigMask) |
        (triggerBits & kAmdGpioTrigMask) |
        kAmdGpioWakeArmBits |
        kAmdGpioStsMask;
    const uint32_t restoreW1cVal = origReg | kAmdGpioStsMask;
    return { true, armVal, restoreW1cVal };
}

/// Detect whether AMDI0030 GPIO Pin 0 (PWRB/LID0) or Pin 54 (MP2C/PWRB) has pending INT_STS (28),
/// WAKE_STS (29), or WAKE_INT_STATUS_REG0/1 bit set. Ignores invalid 0xFFFFFFFF MMIO reads.
inline uint32_t detectAmdGpioWake(uint32_t pin0Reg,
                                  uint32_t pin54Reg,
                                  uint32_t wakeSts0,
                                  uint32_t wakeSts1) {
    uint32_t mask = 0U;
    if ((pin0Reg != 0xFFFFFFFFU && (pin0Reg & kAmdGpioStsMask) != 0U) ||
        (wakeSts0 != 0xFFFFFFFFU && (wakeSts0 & 1U) != 0U)) {
        mask |= kGpioWakeSrcPin0;
        if (pin0Reg != 0xFFFFFFFFU) {
            mask |= (pin0Reg & kAmdGpioStsMask);
        }
    }
    constexpr uint32_t kPin54Wsts1Bit = (1U << (kAmdGpioPin54Idx - 32U));
    if ((pin54Reg != 0xFFFFFFFFU && (pin54Reg & kAmdGpioStsMask) != 0U) ||
        (wakeSts1 != 0xFFFFFFFFU && (wakeSts1 & kPin54Wsts1Bit) != 0U)) {
        mask |= kGpioWakeSrcPin54;
        if (pin54Reg != 0xFFFFFFFFU) {
            mask |= (pin54Reg & kAmdGpioStsMask);
        }
    }
    return mask;
}

struct WakeStatus {
    uint16_t pm1Wake   = 0;
    uint32_t gpeWake   = 0;
    uint32_t gpioWake  = 0;
    uint32_t irrWake   = 0;
    bool     tmrWake   = false;
    bool     shouldWake = false;
};

/// Evaluate hardware wake conditions with optional bag-safety filters:
/// - allowRtcWake=false suppresses kPm1RtcSts so scheduled macOS DarkWake RTC alarms
///   cannot wake a closed laptop in a bag.
/// - strictPhysicalWake=true suppresses external LAPIC IRR wakes so only physical PM1
///   (power/sleep button), GPE0 (EC/lid), or AMDI0030 GPIO Pin 0 events wake the system.
/// - allowTmrWake=true enables diagnostic PM1 timer rollover wakes (kPm1TmrSts).
inline WakeStatus evaluateWakeStatus(uint16_t pm1Sts,
                                     uint32_t gpePending,
                                     uint32_t irrDelta,
                                     bool allowRtcWake = false,
                                     bool strictPhysicalWake = false,
                                     uint32_t gpioWake = 0U,
                                     bool allowTmrWake = false) {
    WakeStatus st;
    const uint16_t pm1Mask = allowRtcWake
        ? kPm1WakeStsMask
        : static_cast<uint16_t>(kPm1WakeStsMask & ~kPm1RtcSts);
    st.pm1Wake    = static_cast<uint16_t>(pm1Sts & pm1Mask);
    st.gpeWake    = gpePending;
    st.gpioWake   = gpioWake;
    st.irrWake    = strictPhysicalWake ? 0U : irrDelta;
    st.tmrWake    = allowTmrWake && ((pm1Sts & kPm1TmrSts) != 0U);
    st.shouldWake = (st.pm1Wake != 0U || st.gpeWake != 0U || st.gpioWake != 0U ||
                     st.irrWake != 0U || st.tmrWake);
    return st;
}

/// Decide whether a wake event should trigger deferred IOPMrootDomain::reportUserInput()
/// to promote DarkWake -> FullWake (turning the display back on).
/// Keeps RTC-only wakes in DarkWake, and honors strictWake + allowUserInput isolation.
inline bool shouldPromoteFullWake(const WakeStatus &wake,
                                  bool testWake,
                                  bool strictWake,
                                  bool allowUserInput = true) {
    if (!allowUserInput) {
        return false;
    }
    const bool physicalGpio = (wake.gpioWake & (kGpioWakeSrcPin0 | kGpioWakeSrcPin54)) != 0U;
    const bool physicalBtn  = (wake.pm1Wake & (kPm1PwrBtnSts | kPm1SlpBtnSts)) != 0U;
    const bool gpeWake      = (wake.gpeWake != 0U);
    const bool devIrrWake   = (!strictWake && wake.irrWake != 0U);
    return physicalGpio || physicalBtn || gpeWake || wake.tmrWake || testWake || devIrrWake;
}

/// Decide whether IOPlatformWakeAction should set IOPMrootDomain["Wake Type"] = "User"
/// before powerChangeDone(SLEEP_STATE) evaluates darkWakeExit (xnu-12377 / Tahoe).
/// Keeps non-Deep-Idle, already-typed, closed-lid, and RTC-only wakes dark.
inline bool shouldPublishWakeTypeUser(uint32_t systemSleepType,
                                      bool wakeTypeAlreadySet,
                                      bool lidOpen,
                                      const WakeStatus &wake,
                                      bool testWake,
                                      bool strictWake,
                                      bool allowUserInput = true) {
    if (systemSleepType != kPmSleepTypeDeepIdle || wakeTypeAlreadySet || !lidOpen) {
        return false;
    }
    return shouldPromoteFullWake(wake, testWake, strictWake, allowUserInput);
}

namespace detail {
inline size_t appendStr(char *dst, size_t cap, size_t pos, const char *src) {
    while (*src != '\0' && (pos + 1U) < cap) {
        dst[pos++] = *src++;
    }
    return pos;
}

inline size_t appendU64(char *dst, size_t cap, size_t pos, uint64_t val) {
    char rev[24];
    size_t n = 0;
    if (val == 0ULL) {
        rev[n++] = '0';
    } else {
        while (val > 0ULL && n < sizeof(rev)) {
            rev[n++] = static_cast<char>('0' + (val % 10ULL));
            val /= 10ULL;
        }
    }
    while (n > 0U && (pos + 1U) < cap) {
        dst[pos++] = rev[--n];
    }
    return pos;
}
} // namespace detail

/// Format active SMU S0i3 IP-block blockers from SmuMetricsTable into `out` as "DISPLAY:1200us NBIO:450us".
/// Returns number of blocking IP blocks found.
inline uint32_t formatSmuBlockers(const SmuMetricsTable &m,
                                  uint32_t activeConstraints,
                                  char *out,
                                  size_t outSize) {
    if (out != nullptr && outSize > 0U) {
        out[0] = '\0';
    }
    size_t pos = 0;
    uint32_t count = 0;

    for (uint32_t bit = 0; bit < 32U; ++bit) {
        if (activeConstraints != 0U && (activeConstraints & (1U << bit)) == 0U) {
            continue;
        }
        const uint64_t blockedUs = m.timeConditionNotMetLastUs[bit];
        if (blockedUs == 0ULL) {
            continue;
        }
        count++;
        if (out == nullptr || outSize < 2U) {
            continue;
        }

        if (count > 1U) {
            if (pos + 2U >= outSize) {
                continue;
            }
            pos = detail::appendStr(out, outSize, pos, " ");
        }

        if (bit < (sizeof(kPhoenixIpBlocks) / sizeof(kPhoenixIpBlocks[0]))) {
            pos = detail::appendStr(out, outSize, pos, kPhoenixIpBlocks[bit].name);
        } else {
            pos = detail::appendStr(out, outSize, pos, "IP");
            pos = detail::appendU64(out, outSize, pos, bit);
        }
        pos = detail::appendStr(out, outSize, pos, ":");
        pos = detail::appendU64(out, outSize, pos, blockedUs);
        pos = detail::appendStr(out, outSize, pos, "us");
    }

    if (out != nullptr && outSize > 0U) {
        out[pos < outSize ? pos : (outSize - 1U)] = '\0';
    }
    return count;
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

struct IoapicRteUpdate {
    bool     valid = false;
    uint32_t newLo = 0;
    uint32_t newHi = 0;
};

/// Compute unmasked IOAPIC redirection table entry routed to BSP when physical
/// destination mode is used. Refuses unallocated/exception vectors (< 0x20 or >= 0xF0).
/// When forceLevelLow=true (AMDI0030 IRQ 7), also enforces Level-Triggered + Active-Low (0xA000).
inline IoapicRteUpdate computeWakeIoapicRte(uint32_t origLo,
                                            uint32_t origHi,
                                            uint8_t bspApicId,
                                            bool forceLevelLow = false) {
    const uint32_t vector = origLo & 0xFFU;
    if (vector < 0x20U || vector >= 0xF0U) {
        return { false, origLo, origHi };
    }
    uint32_t newLo = origLo & ~kIoapicRteMaskBit;
    if (forceLevelLow) {
        newLo |= kIoapicRteLevelLowMask;
    }
    uint32_t newHi = origHi;
    if (((origLo >> 11) & 1U) == 0U) {
        newHi = (origHi & 0x00FFFFFFU) | (static_cast<uint32_t>(bspApicId) << 24);
    }
    return { true, newLo, newHi };
}

/// Extract per-CPU `cpu_halt_state` struct offset from XNU `_pmCPUHalt` machine code.
/// Looks for `c7 83 <disp32> <imm32>` (`mov dword ptr [rbx + disp32], imm32`) where
/// a 4-byte-aligned disp32 in [0x100, 0x4000] appears with BOTH imm32=3 (HALTED)
/// and imm32=1 (NORMAL). Returns disp32 (e.g. 0x15e8 on Tahoe), or 0 if not found.
inline uint32_t extractCpuHaltStateOffset(const uint8_t *code, size_t len) {
    if (code == nullptr || len < 20U) {
        return 0U;
    }
    struct Cand {
        uint32_t off = 0U;
        bool     sawOne = false;
        bool     sawThree = false;
    };
    Cand cands[8] {};
    size_t nCands = 0U;

    for (size_t i = 0; i + 10U <= len; ++i) {
        if (code[i] != 0xC7U || code[i + 1] != 0x83U) {
            continue;
        }
        const uint32_t disp =
            static_cast<uint32_t>(code[i + 2]) |
            (static_cast<uint32_t>(code[i + 3]) << 8) |
            (static_cast<uint32_t>(code[i + 4]) << 16) |
            (static_cast<uint32_t>(code[i + 5]) << 24);
        const uint32_t imm =
            static_cast<uint32_t>(code[i + 6]) |
            (static_cast<uint32_t>(code[i + 7]) << 8) |
            (static_cast<uint32_t>(code[i + 8]) << 16) |
            (static_cast<uint32_t>(code[i + 9]) << 24);

        if (disp < 0x100U || disp > 0x4000U || (disp & 0x3U) != 0U) {
            continue;
        }
        if (imm != 1U && imm != 3U) {
            continue;
        }
        size_t idx = nCands;
        for (size_t k = 0; k < nCands; ++k) {
            if (cands[k].off == disp) {
                idx = k;
                break;
            }
        }
        if (idx == nCands) {
            if (nCands >= 8U) {
                continue;
            }
            cands[nCands].off = disp;
            idx = nCands++;
        }
        if (imm == 1U) {
            cands[idx].sawOne = true;
        } else {
            cands[idx].sawThree = true;
        }
        if (cands[idx].sawOne && cands[idx].sawThree) {
            return disp;
        }
    }
    return 0U;
}

/// Only accept extended CMOS indices (0x80..0xFF) via ports 0x72/0x73; never
/// touch standard checksummed CMOS (0x00..0x7F).
inline bool isValidTraceIndex(uint32_t idx) {
    return (idx >= 0x80U && idx <= 0xFFU);
}

/// Only overwrite an empty byte or our own 0xA0..0xAF trace marker.
inline bool isSafeTraceSlotValue(uint8_t val) {
    return (val == 0x00U || (val >= 0xA0U && val <= 0xAFU));
}

/// Clamp opt-in Stage 1 self-exit timeout (amds0ix_test_ms) to [0, kMaxTestWakeMs].
inline uint32_t clampTestWakeMs(uint32_t rawMs) {
    return (rawMs > kMaxTestWakeMs) ? kMaxTestWakeMs : rawMs;
}

/// Check whether accumulated PM_TMR ticks reached the opt-in Stage 1 test timeout.
/// Always returns false when testMs == 0 (bag-safe default).
inline bool shouldTriggerTestWake(uint64_t elapsedPmTmrTicks, uint32_t testMs) {
    if (testMs == 0U) {
        return false;
    }
    const uint64_t clamped = static_cast<uint64_t>(clampTestWakeMs(testMs));
    const uint64_t targetTicks = (clamped * kPmTmrFreqHz) / 1000ULL;
    return elapsedPmTmrTicks >= targetTicks;
}

/// Clamp calibrated TSC frequency into sane x86-64 bounds [500 MHz, 8 GHz].
inline uint64_t clampTscFreqHz(uint64_t hz) {
    if (hz < kMinTscFreqHz || hz > kMaxTscFreqHz) {
        return kDefaultTscFreqHz;
    }
    return hz;
}

/// Compute AMD MWAITX EBX software timer value (in P0 TSC cycles) for a bounded wait slice.
inline uint32_t computeMwaitxSliceEbx(uint64_t tscFreqHz, uint32_t sliceMs) {
    const uint64_t hz = clampTscFreqHz(tscFreqHz);
    const uint64_t ms = (sliceMs == 0U) ? 1U : static_cast<uint64_t>(sliceMs);
    const uint64_t cycles = (hz / 1000ULL) * ms;
    if (cycles == 0ULL) {
        return 1U;
    }
    return (cycles > 0xFFFFFFFFULL) ? 0xFFFFFFFFU : static_cast<uint32_t>(cycles);
}

/// Format safe extended CMOS trace indices (0x80..0xFF) from a 128-byte read-only snapshot.
/// Returns total number of free/trace-safe slots found across 0x80..0xFF.
inline uint32_t formatFreeTraceSlots(const uint8_t values[128],
                                     char *out,
                                     size_t outSize,
                                     uint32_t maxSlots = 8U) {
    if (out != nullptr && outSize > 0U) {
        out[0] = '\0';
    }
    if (values == nullptr) {
        return 0U;
    }
    static constexpr char kHex[] = "0123456789abcdef";
    uint32_t totalFree = 0U;
    uint32_t shown = 0U;
    size_t pos = 0U;
    for (uint32_t i = 0U; i < 128U; ++i) {
        if (!isSafeTraceSlotValue(values[i])) {
            continue;
        }
        totalFree++;
        if (out == nullptr || outSize < 5U || shown >= maxSlots) {
            continue;
        }
        const size_t need = (shown > 0U) ? 5U : 4U;
        if (pos + need + 1U > outSize) {
            continue;
        }
        if (shown > 0U) {
            out[pos++] = ' ';
        }
        const uint8_t idx = static_cast<uint8_t>(0x80U + i);
        out[pos++] = '0';
        out[pos++] = 'x';
        out[pos++] = kHex[(idx >> 4) & 0x0FU];
        out[pos++] = kHex[idx & 0x0FU];
        shown++;
    }
    if (out != nullptr && outSize > 0U) {
        out[pos < outSize ? pos : (outSize - 1U)] = '\0';
    }
    return totalFree;
}

inline const char *traceStageName(uint8_t stage) {
    switch (stage) {
        case kTraceNone:              return "none";
        case kTraceBoot:              return "boot_init";
        case kTraceSleepAction:       return "sleep_action_start";
        case kTraceD3Entered:         return "d3_entered";
        case kTraceDsmDispOff:        return "dsm_display_off";
        case kTraceDsmEntered:        return "dsm_entered";
        case kTraceSleepPlatform:     return "sleep_platform_enter";
        case kTraceHaltEnter:         return "halt_enter";
        case kTraceSmuLogStart:       return "smu_log_start";
        case kTraceSmuHintOn:         return "smu_os_hint_1";
        case kTraceIdleFirstWake:     return "idle_first_wake";
        case kTraceWakeLoopExit:      return "wake_loop_exit";
        case kTraceSmuHintOff:        return "smu_os_hint_0";
        case kTraceSleepPlatformExit: return "sleep_platform_exit";
        case kTraceWakeAction:        return "wake_action_start";
        case kTraceDsmExited:         return "dsm_exited";
        case kTracePublished:         return "telemetry_published";
        default:                      return "unknown";
    }
}

} // namespace AMDS0ix

#endif // AMD_S0IX_CORE_HPP
