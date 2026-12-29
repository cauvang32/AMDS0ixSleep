/*
 * AMDS0ixSleep.cpp - AMD Phoenix S0ix (s2idle) + EC Sleep/Wake Lilu Plugin
 *
 * Bridges macOS Tahoe's native 64-bit S0 deep-idle path (_acpi_idle_kernel)
 * to AMD Ryzen 7040 (Phoenix) Modern Standby hardware:
 *   1. Forces S3 sleep types (1, 2, 3, 7) to ACPI_STATE_S0 in AppleACPIPlatform
 *      so XNU enters _acpi_idle_kernel (staying in 64-bit long mode without
 *      requiring a BIOS S3 FACS waking vector).
 *   2. Evaluates \_SB_.PEP_ (AMDI0009) LPS0 _DSM Display Off/On and LPS0
 *      Entry/Exit hooks around sleepPlatform() so the ASUS EC sleeps & wakes
 *      LEDs/thermal state cleanly.
 *   3. Intercepts _pmCPUHalt(3) with interrupts masked (IF=0), suppresses RTC
 *      DarkWake alarms by default for backpack safety, clears stale GPE0/PM1
 *      status, resets/starts SMU S0i3 logging, sends SMU_MSG_OS_HINT(1), halts
 *      CPU0 in deep C3/C2/MWAIT until wake, sends SMU_MSG_OS_HINT(0), dumps
 *      SMU idlemask + S0i3 hardware metrics via SMU_MSG_LOG_DUMP_DATA, and
 *      publishes diagnostics to syslog + IORegistry (IOPMrootDomain).
 */

#include <Headers/plugin_start.hpp>
#include <Headers/kern_api.hpp>
#include <Headers/kern_util.hpp>

#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <IOKit/acpi/IOACPIPlatformDevice.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <machine/machine_routines.h>

extern "C" {
#include <i386/pmCPU.h>
#include <kern/clock.h>
#include <kern/thread_call.h>
}

#include "AMDS0ixSleep.hpp"

// Compile-time ABI guard against macOS Tahoe XNU disassembly of _pmCPUHalt / _pmCPUExitHalt / _pmKextRegister
static_assert(PM_DISPATCH_VERSION == 102, "PM_DISPATCH_VERSION mismatch");
static_assert(offsetof(x86_lcpu_t, cpu_num) == 0x44, "x86_lcpu_t.cpu_num offset mismatch");
static_assert(offsetof(x86_lcpu_t, pnum)    == 0x4C, "x86_lcpu_t.pnum offset mismatch");
static_assert(offsetof(x86_lcpu_t, state)   == 0x58, "x86_lcpu_t.state offset mismatch");
static_assert(offsetof(x86_lcpu_t, stopped) == 0x5C, "x86_lcpu_t.stopped offset mismatch");
static_assert(offsetof(pmDispatch_t, MachineIdle)      == 0x10, "pmDispatch_t.MachineIdle offset mismatch");
static_assert(offsetof(pmDispatch_t, pmCPUHalt)        == 0x48, "pmDispatch_t.pmCPUHalt offset mismatch");
static_assert(offsetof(pmDispatch_t, exitHalt)         == 0x90, "pmDispatch_t.exitHalt offset mismatch");
static_assert(offsetof(pmDispatch_t, exitHaltToOff)    == 0x98, "pmDispatch_t.exitHaltToOff offset mismatch");
static_assert(offsetof(pmDispatch_t, pmIPIHandler)     == 0xC0, "pmDispatch_t.pmIPIHandler offset mismatch");
static_assert(offsetof(pmCallBacks_t, initComplete)    == 0x10, "pmCallBacks_t.initComplete offset mismatch");
static_assert(offsetof(pmCallBacks_t, GetMyLCPU)       == 0x38, "pmCallBacks_t.GetMyLCPU offset mismatch");
static_assert(offsetof(pmCallBacks_t, pmSendIPI)       == 0x88, "pmCallBacks_t.pmSendIPI offset mismatch");
static_assert(offsetof(pmCallBacks_t, InterruptPending)== 0xB8, "pmCallBacks_t.InterruptPending offset mismatch");

namespace {

using namespace AMDS0ix;

// -----------------------------------------------------------------------------
// Low-level x86 Port I/O, MSR & CPUID helpers
// -----------------------------------------------------------------------------

static inline uint8_t ioIn8(uint16_t port) {
    uint8_t val = 0;
    __asm__ volatile("inb %1, %0" : "=a"(val) : "Nd"(port));
    return val;
}

static inline uint16_t ioIn16(uint16_t port) {
    uint16_t val = 0;
    __asm__ volatile("inw %1, %0" : "=a"(val) : "Nd"(port));
    return val;
}

static inline uint32_t ioIn32(uint16_t port) {
    uint32_t val = 0;
    __asm__ volatile("inl %1, %0" : "=a"(val) : "Nd"(port));
    return val;
}

static inline void ioOut16(uint16_t port, uint16_t val) {
    __asm__ volatile("outw %0, %1" :: "a"(val), "Nd"(port));
}

static inline void ioOut32(uint16_t port, uint32_t val) {
    __asm__ volatile("outl %0, %1" :: "a"(val), "Nd"(port));
}

static inline uint32_t pciCfgRead32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t reg) {
    uint64_t rflags = 0;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(rflags) :: "memory");
    ioOut32(kPciCfgAddrPort, makePciCfgAddr(bus, dev, fn, reg));
    const uint32_t val = ioIn32(kPciCfgDataPort);
    if ((rflags & 0x200ULL) != 0ULL) {
        __asm__ volatile("sti" ::: "memory");
    }
    return val;
}

static inline uint16_t pciCfgRead16(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t reg) {
    uint64_t rflags = 0;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(rflags) :: "memory");
    ioOut32(kPciCfgAddrPort, makePciCfgAddr(bus, dev, fn, reg));
    const uint16_t val = ioIn16(static_cast<uint16_t>(kPciCfgDataPort + (reg & 2U)));
    if ((rflags & 0x200ULL) != 0ULL) {
        __asm__ volatile("sti" ::: "memory");
    }
    return val;
}

static inline void pciCfgWrite16(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t reg, uint16_t val) {
    uint64_t rflags = 0;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(rflags) :: "memory");
    ioOut32(kPciCfgAddrPort, makePciCfgAddr(bus, dev, fn, reg));
    ioOut16(static_cast<uint16_t>(kPciCfgDataPort + (reg & 2U)), val);
    if ((rflags & 0x200ULL) != 0ULL) {
        __asm__ volatile("sti" ::: "memory");
    }
}

static inline void pciCfgWrite32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t reg, uint32_t val) {
    uint64_t rflags = 0;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(rflags) :: "memory");
    ioOut32(kPciCfgAddrPort, makePciCfgAddr(bus, dev, fn, reg));
    ioOut32(kPciCfgDataPort, val);
    if ((rflags & 0x200ULL) != 0ULL) {
        __asm__ volatile("sti" ::: "memory");
    }
}

static inline uint32_t smnRead32Direct(uint8_t idxReg, uint8_t dataReg, uint32_t smnAddr) {
    uint64_t rflags = 0;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(rflags) :: "memory");
    ioOut32(kPciCfgAddrPort, makePciCfgAddr(0U, 0U, 0U, idxReg));
    const uint32_t prevIdx = ioIn32(kPciCfgDataPort);
    ioOut32(kPciCfgAddrPort, makePciCfgAddr(0U, 0U, 0U, idxReg));
    ioOut32(kPciCfgDataPort, smnAddr);
    ioOut32(kPciCfgAddrPort, makePciCfgAddr(0U, 0U, 0U, dataReg));
    const uint32_t val = ioIn32(kPciCfgDataPort);
    ioOut32(kPciCfgAddrPort, makePciCfgAddr(0U, 0U, 0U, idxReg));
    ioOut32(kPciCfgDataPort, prevIdx);
    if ((rflags & 0x200ULL) != 0ULL) {
        __asm__ volatile("sti" ::: "memory");
    }
    return val;
}

static inline void smnWrite32Direct(uint8_t idxReg, uint8_t dataReg, uint32_t smnAddr, uint32_t val) {
    uint64_t rflags = 0;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(rflags) :: "memory");
    ioOut32(kPciCfgAddrPort, makePciCfgAddr(0U, 0U, 0U, idxReg));
    const uint32_t prevIdx = ioIn32(kPciCfgDataPort);
    ioOut32(kPciCfgAddrPort, makePciCfgAddr(0U, 0U, 0U, idxReg));
    ioOut32(kPciCfgDataPort, smnAddr);
    ioOut32(kPciCfgAddrPort, makePciCfgAddr(0U, 0U, 0U, dataReg));
    ioOut32(kPciCfgDataPort, val);
    ioOut32(kPciCfgAddrPort, makePciCfgAddr(0U, 0U, 0U, idxReg));
    ioOut32(kPciCfgDataPort, prevIdx);
    if ((rflags & 0x200ULL) != 0ULL) {
        __asm__ volatile("sti" ::: "memory");
    }
}

static bool sendDxioPciePowerCmd(uint32_t lane, uint32_t op) {
    bool ready = false;
    for (uint32_t i = 0U; i < 500U; ++i) {
        if ((smnRead32Direct(kPciSmnAltIndexReg, kPciSmnAltDataReg, kSmnDxioMboxCmd) & kDxioMboxReadyBit) != 0U) {
            ready = true;
            break;
        }
        IODelay(100);
    }
    if (!ready) {
        return false;
    }
    smnWrite32Direct(kPciSmnAltIndexReg, kPciSmnAltDataReg, kSmnDxioMboxArg0, lane);
    smnWrite32Direct(kPciSmnAltIndexReg, kPciSmnAltDataReg, kSmnDxioMboxArg1, op);
    smnWrite32Direct(kPciSmnAltIndexReg, kPciSmnAltDataReg, kSmnDxioMboxArg2, 0U);
    smnWrite32Direct(kPciSmnAltIndexReg, kPciSmnAltDataReg, kSmnDxioMboxArg3, 0U);
    smnWrite32Direct(kPciSmnAltIndexReg, kPciSmnAltDataReg, kSmnDxioMboxArg4, 0U);
    smnWrite32Direct(kPciSmnAltIndexReg, kPciSmnAltDataReg, kSmnDxioMboxArg5, 0U);
    smnWrite32Direct(kPciSmnAltIndexReg, kPciSmnAltDataReg, kSmnDxioMboxCmd, kDxioCmdPciePower);
    smnWrite32Direct(kPciSmnAltIndexReg, kPciSmnAltDataReg, kSmnDxioMboxDoorbell, 0xFFFFFFFFU);
    for (uint32_t i = 0U; i < 1000U; ++i) {
        if ((smnRead32Direct(kPciSmnAltIndexReg, kPciSmnAltDataReg, kSmnDxioMboxCmd) & kDxioMboxReadyBit) != 0U) {
            return true;
        }
        IODelay(100);
    }
    return false;
}

static inline void ioOut8(uint16_t port, uint8_t val) {
    __asm__ volatile("outb %0, %1" :: "a"(val), "Nd"(port));
}

static inline uint64_t rdmsr64(uint32_t msr) {
    uint32_t lo = 0, hi = 0;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return (static_cast<uint64_t>(hi) << 32) | lo;
}

static inline void wrmsr64(uint32_t msr, uint64_t val) {
    __asm__ volatile("wrmsr" :: "a"(static_cast<uint32_t>(val)),
                                "d"(static_cast<uint32_t>(val >> 32)),
                                "c"(msr));
}

static inline void cpuid4(uint32_t leaf, uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d) {
    __asm__ volatile("cpuid" : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d) : "a"(leaf), "c"(0));
}

static inline uint8_t cmosExtRead(uint8_t reg) {
    ioOut8(0x72U, reg);
    return ioIn8(0x73U);
}

static inline void cmosExtWrite(uint8_t reg, uint8_t val) {
    ioOut8(0x72U, reg);
    ioOut8(0x73U, val);
}

static inline void doMonitor(const void *addr) {
    __asm__ volatile("monitor" :: "a"(addr), "c"(0), "d"(0));
}

static inline void doMwait(uint32_t hintEax, uint32_t ecxExt) {
    __asm__ volatile("mwait" :: "a"(hintEax), "c"(ecxExt));
}

static inline uint64_t rdtsc64() {
    uint32_t lo = 0, hi = 0;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return (static_cast<uint64_t>(hi) << 32) | lo;
}

static inline void doMonitorX(const void *addr) {
    __asm__ volatile(".byte 0x0f, 0x01, 0xfa" :: "a"(addr), "c"(0U), "d"(0U) : "memory");
}

static inline void doMwaitX(uint32_t hintEax, uint32_t ecxExt, uint32_t timeoutEbx) {
    __asm__ volatile(".byte 0x0f, 0x01, 0xfb" :: "a"(hintEax), "b"(timeoutEbx), "c"(ecxExt) : "memory");
}

// -----------------------------------------------------------------------------
// Global State (populated before sleep; safe with IF=0 during _pmCPUHalt)
// -----------------------------------------------------------------------------

static Config gCfg {};

static volatile uint8_t gHwReady      = 0;
static volatile uint8_t gInitBusy     = 0;
static volatile bool    gInitStopped  = false;
static bool             gCpuInitDone  = false;
static uint32_t         gInitAttempts = 0;
static bool             gPmHaltRouted = false;
static bool             gAcpiRouted   = false;
static uint32_t         gCpuHaltStateOff = 0;
static volatile bool    gApC3ParkingArmed = false;
static volatile uint32_t gApC3ParkedCount = 0;
static volatile uint32_t gApHalts         = 0;
static volatile uint32_t gApWakes         = 0;
static volatile uint32_t gBspFallbackHalts = 0;
static volatile bool    gInS0ix                  = false;
static volatile bool    gHaltArmed               = false;
static volatile bool    gPlatformActionsRegistered = false;
static volatile bool    gLps0EnteredInSleepAction = false;
static uint32_t         gSleepCount              = 0;
static uint32_t         gUserInputCalls          = 0;
static uint32_t         gLps0EnterOkMask         = 0;
static uint32_t         gLps0ExitOkMask          = 0;

// Native XNU pmKextRegister(102) dispatch state
struct alignas(64) CpuWakeSlot {
    volatile uint32_t flag;
    uint8_t pad[60];
};
static_assert(sizeof(CpuWakeSlot) == 64U, "CpuWakeSlot size");

static CpuWakeSlot      gWake[kMaxCpus] {};
static pmDispatch_t     gPmDispatch {};
static pmCallBacks_t    gXnuPm {};
static volatile bool    gPmRegistered          = false;
static volatile bool    gPmSymbolsSolved       = false;
static volatile bool    gPlatformActionStarted = false;
static volatile bool    gPmRegAttempted        = false;
using PmKextRegisterFn = void (*)(uint32_t, pmDispatch_t *, pmCallBacks_t *);
using PmUnRegisterFn   = void (*)(pmDispatch_t *);
using ReportUserInputFn = void (*)(IOPMrootDomain *);
static PmKextRegisterFn gFnPmKextRegister      = nullptr;
static PmUnRegisterFn   gFnPmUnRegister        = nullptr;
static ReportUserInputFn gFnReportUserInput    = nullptr;
static pmDispatch_t   **gPtrPmDispatch         = nullptr;
static uint8_t          gLapicPmVec            = kDefaultLapicPmVec;

// Cacheline-aligned scratch word for MONITOR/MWAIT
alignas(64) static volatile uint32_t gMwaitLine = 0;

// Opt-in extended CMOS stage trace state
static bool             gTraceInitialized = false;
static bool             gTraceActive      = false;
static bool             gTraceRefused     = false;
static bool             gTraceWriteOk     = false;
static uint8_t          gPrevTraceByte    = 0;
static uint8_t          gCurTraceByte     = 0;
static bool             gFreeSlotsScanned = false;
static uint32_t         gFreeTraceCount   = 0;
static char             gFreeTraceBuf[48] {};

// ACPI / FADT
static const AcpiFadtLayout *gFadt = nullptr;

// LPS0 PEP Device & supported _DSM function bitmasks / revisions
static IOACPIPlatformDevice *gPepDev   = nullptr;
static uint32_t              gMsftMask = 0;
static uint32_t              gMsftRev  = 0;
static uint32_t              gAmdMask  = 0;
static uint32_t              gAmdRev   = 0;

// ASUS ATKD (Keyboard Backlight), AMDI0030 GPIO & LID0 ACPI Devices
static IOACPIPlatformDevice *gAtkdDev        = nullptr;
static IOACPIPlatformDevice *gGpioDev        = nullptr;
static IOACPIPlatformDevice *gLidDev         = nullptr;
static bool                  gKbdBlSaved     = false;
static bool                  gKbdBlTurnedOff = false;
static uint32_t              gKbdBlDstsRaw   = 0;
static uint32_t              gSavedKbdBlLevel = 0;
static bool                  gWakeTypePublished = false;
static bool                  gLastLidOpen       = true;

// AMD PMC Mailbox MMIO & SMU S0i3 DRAM Metrics Mapping
static IOMemoryMap      *gPmcMap            = nullptr;
static volatile uint8_t *gPmcVa             = nullptr;
static uint32_t          gMsgReg            = kPhoenixMsgReg;
static uint32_t          gRespReg           = kPhoenixRespReg;
static uint32_t          gArgReg            = kPhoenixArgReg;
static uint32_t          gIdlemaskReg       = kPhoenixIdlemaskReg;

static uint32_t          gSmuVersion        = 0;
static uint32_t          gActiveConstraints = 0;
static IOMemoryMap      *gSmuMetricsMap     = nullptr;
static volatile uint8_t *gSmuMetricsVa      = nullptr;
static IOMemoryMap      *gFchSscMap         = nullptr;
static volatile uint8_t *gFchSscVa          = nullptr;
static IOMemoryMap      *gHpetMap           = nullptr;
static volatile uint32_t *gHpetVa           = nullptr;
static uint32_t          gHpetFixCount      = 0;
static bool              gAmdGpioPresent    = false;
static uint32_t          gGpioPin0Boot      = 0U;
static uint32_t          gGpioPin54Boot     = 0U;

struct SavedD3Pci {
    IOPCIDevice *dev            = nullptr;
    uint8_t      pmCap          = 0;
    uint16_t     origPmcsr      = 0;
    uint8_t      bus            = 0;
    uint8_t      slot           = 0;
    uint8_t      func           = 0;
    uint16_t     vid            = 0;
    uint16_t     did            = 0;
    bool         saveFullHeader = false;
    uint16_t     savedCmd       = 0;
    uint32_t     savedHdr[16] {};
};

static constexpr uint32_t kMaxD3Saved = 24U;
static SavedD3Pci         gD3Saved[kMaxD3Saved] {};
static uint32_t           gD3SavedCount = 0U;
static char               gD3SummaryBuf[256] {};

// NVIDIA discrete GPU (e.g. RTX 4060 AD107 01:00.0 + sibling HDMI Audio 01:00.1)
// Discovered at boot; accessed via direct CF8/CFC during sleep/wake so IOPCIFamily's
// kConfigOpPaused(shadowed) state never blocks or shadows hardware PMCSR / FLR ops.
struct NvidiaGpuInfo {
    bool     found          = false;
    uint8_t  bus            = 0;
    uint8_t  slot           = 0;
    uint8_t  func           = 0;
    uint16_t vid            = 0;
    uint16_t did            = 0;
    uint8_t  pmCap          = 0;
    uint8_t  pcieCap        = 0;
    bool     flrSupported   = false;
    uint16_t pmcsrBoot      = 0;
    uint16_t cmdBoot        = 0;
    bool     audioFound     = false;
    uint8_t  audioFunc      = 1;
    uint16_t audioDid       = 0;
    uint8_t  audioPmCap     = 0;
    uint16_t audioPmcsrBoot = 0;
    // Parent PCIe root port (e.g. 00:01.1 GPP0 1022:14ed) + PERST#/PWOK GPIO snapshots
    bool     rpFound        = false;
    bool     rpIsPhoenixGpp0 = false;
    uint8_t  rpBus          = 0;
    uint8_t  rpSlot         = 0;
    uint8_t  rpFunc         = 0;
    uint16_t rpVid          = 0;
    uint16_t rpDid          = 0;
    uint8_t  rpPmCap        = 0;
    uint8_t  rpPcieCap      = 0;
    uint32_t perstGpioBoot  = 0;
    uint32_t pwokGpioBoot   = 0;
    // Active sleep transition state (for restore in finishS0ixWakeActions)
    bool     enteredD3      = false;
    uint16_t origPmcsr      = 0;
    bool     audioEnteredD3 = false;
    uint16_t audioOrigPmcsr = 0;
    bool     perstAsserted  = false;
    uint32_t origPerstGpio  = 0;
    uint16_t origRpSlotCtl  = 0;
    uint16_t origRpDevCtl2  = 0;
    uint16_t origRpCmd      = 0;
    uint16_t origRpPmcsr    = 0;
};

static NvidiaGpuInfo gNvGpu {};
static char          gNvGpuBdfBuf[16] = "none";

// Last Sleep Telemetry (written inside halt with IF=0, read after wake)
struct LastSleepSummary {
    uint32_t   iters                 = 0;
    uint32_t   pmTmrTicks            = 0;
    uint64_t   fchS0i3ResidencyUs    = 0;
    uint32_t   enterResp             = 0;
    uint32_t   exitResp              = 0;
    uint32_t   dumpResp              = 0;
    uint32_t   idlemaskBefore        = 0;
    uint32_t   idlemaskAfter         = 0;
    uint32_t   sciRteBefore          = 0;
    uint32_t   sciRteDuring          = 0;
    uint32_t   gpioRteBefore         = 0;
    uint32_t   gpioRteDuring         = 0;
    uint32_t   gpioPin0Before        = 0;
    uint32_t   gpioPin0During        = 0;
    uint32_t   gpioPin54Before       = 0;
    uint32_t   gpioPin54During       = 0;
    uint32_t   gpioWakeSts0Before    = 0;
    uint32_t   gpioWakeSts1Before    = 0;
    uint32_t   gpioWakeSts0During    = 0;
    uint32_t   gpioWakeSts1During    = 0;
    uint8_t    ecStsBefore           = 0;
    uint32_t   ecDrainedCount        = 0;
    uint8_t    ecLastQuery           = 0;
    uint16_t   pm1EnDuring           = 0;
    uint32_t   gpe0EnDuring          = 0;
    uint32_t   lps0EnterOkMask       = 0;
    uint32_t   lps0ExitOkMask        = 0;
    uint32_t   apC3Parked            = 0;
    uint32_t   d3UnboundCount        = 0;
    uint16_t   nvGpuPmcsrBefore      = 0;
    uint16_t   nvGpuPmcsrSleep       = 0;
    uint16_t   nvGpuPmcsrWake        = 0;
    uint16_t   nvGpuCmdWake          = 0;
    uint16_t   nvGpuVendorWake       = 0;
    bool       nvGpuFlrDone          = false;
    uint32_t   nvGpuFlrWaitMs        = 0;
    bool       nvGpuPerstDone        = false;
    uint32_t   nvGpuPerstWaitMs      = 0;
    bool       nvGpuDxioDownOk       = false;
    bool       nvGpuDxioUpOk         = false;
    uint8_t    nvGpuLcBefore         = 0;
    uint8_t    nvGpuLcSleep          = 0;
    uint8_t    nvGpuLcWake           = 0;
    uint8_t    bspApicId             = 0;
    WakeStatus wake                  = {};
    bool       testWake              = false;
    bool       mwaitxUsed            = false;
    bool       wakeTypePublished     = false;
    bool       lidOpenOnWake         = true;
    bool       spinAbort             = false;
    bool       lps0ViaPlatformAction = false;
    bool       valid                 = false;
};

static LastSleepSummary gLastSummary    = {};
static SmuMetricsTable  gLastMetrics    = {};
static bool             gHasLastMetrics = false;

// LAPIC IRR Monitoring & I/O APIC Wake Routing
static bool              gX2apic        = false;
static uint8_t           gBspApicId     = 0;
static IOMemoryMap      *gLapicMap      = nullptr;
static volatile uint8_t *gLapicVa       = nullptr;
static IOMemoryMap      *gIoapicMap     = nullptr;
static volatile uint8_t *gIoapicVa      = nullptr;
static uint32_t          gIoapicMaxRedir = 0;

// CPU C-state & MWAIT/MWAITX Capabilities
static uint16_t gCStateBase    = kDefaultCStateBase;
static bool     gMwaitIbe      = false;
static bool     gMwaitxAvail   = false;
static bool     gTscCalibrated = false;
static uint64_t gTscFreqHz     = kDefaultTscFreqHz;

// Deferred init & post-wake telemetry / FullWake promotion threads
static thread_call_t gInitCall     = nullptr;
static thread_call_t gPublishCall  = nullptr;
static thread_call_t gFullWakeCall = nullptr;

// Hooked function pointers
static mach_vm_address_t orgPmCPUHalt                  = 0;
static mach_vm_address_t orgGetSystemStateForSleepType = 0;
static mach_vm_address_t orgSleepPlatform              = 0;

static const char *kextACPIPath[] {
    "/System/Library/Extensions/AppleACPIPlatform.kext/Contents/MacOS/AppleACPIPlatform"
};

static KernelPatcher::KextInfo kextACPI {
    "com.apple.driver.AppleACPIPlatform",
    kextACPIPath,
    arrsize(kextACPIPath),
    {true},
    {},
    KernelPatcher::KextInfo::Unloaded
};

// -----------------------------------------------------------------------------
// Hardware Probe Helpers & PMC Mailbox
// -----------------------------------------------------------------------------

static bool isAmdCpu() {
    uint32_t eax = 0, ebx = 0, ecx = 0, edx = 0;
    cpuid4(0, &eax, &ebx, &ecx, &edx);
    // "AuthenticAMD" -> EBX='Auth', EDX='enti', ECX='cAMD'
    return (ebx == 0x68747541U && edx == 0x69746E65U && ecx == 0x444D4163U);
}

static uint32_t smnRead32(IOPCIDevice *root, uint32_t smnAddr) {
    root->configWrite32(kPciSmnIndexReg, smnAddr);
    return root->configRead32(kPciSmnDataReg);
}

static inline uint32_t pmcRead32(uint32_t off) {
    return *reinterpret_cast<volatile uint32_t *>(gPmcVa + off);
}

static inline void pmcWrite32(uint32_t off, uint32_t val) {
    *reinterpret_cast<volatile uint32_t *>(gPmcVa + off) = val;
}

static bool pmcWaitReady(uint32_t timeoutUs) {
    for (uint32_t i = 0; i < timeoutUs; ++i) {
        if (pmcRead32(gRespReg) != 0U) {
            return true;
        }
        IODelay(1);
    }
    return (pmcRead32(gRespReg) != 0U);
}

static uint32_t pmcSendCmd(uint32_t msg, uint32_t arg, uint32_t *outArg = nullptr) {
    if (gPmcVa == nullptr) {
        return 0U;
    }
    if (!pmcWaitReady(100000U)) {
        return 0xFFFFFFFFU;
    }
    pmcWrite32(gRespReg, 0U);
    pmcWrite32(gArgReg, arg);
    pmcWrite32(gMsgReg, msg);
    if (!pmcWaitReady(100000U)) {
        return 0xFFFFFFFEU;
    }
    const uint32_t resp = pmcRead32(gRespReg);
    if (resp == kSmuRespOk && outArg != nullptr) {
        IODelay(2000); // Match Linux amd_pmc: PMFW may lag populating argument register
        *outArg = pmcRead32(gArgReg);
    }
    return resp;
}

static uint32_t evalDsmMask(IOACPIPlatformDevice *dev, const uint8_t uuid[16], uint32_t rev) {
    OSData *uuidObj  = OSData::withBytes(uuid, 16);
    OSNumber *revObj = OSNumber::withNumber(static_cast<unsigned long long>(rev), 32);
    OSNumber *fnObj  = OSNumber::withNumber(0ULL, 32);
    OSArray *pkgObj  = OSArray::withCapacity(1);
    if (!uuidObj || !revObj || !fnObj || !pkgObj) {
        if (uuidObj) uuidObj->release();
        if (revObj)  revObj->release();
        if (fnObj)   fnObj->release();
        if (pkgObj)  pkgObj->release();
        return 0;
    }

    OSObject *params[4] = { uuidObj, revObj, fnObj, pkgObj };
    OSObject *result = nullptr;
    uint32_t mask = 0;

    if (dev->evaluateObject("_DSM", &result, params, 4, 0) == kIOReturnSuccess && result != nullptr) {
        if (OSData *data = OSDynamicCast(OSData, result)) {
            const uint8_t *bytes = static_cast<const uint8_t *>(data->getBytesNoCopy());
            const unsigned int len = data->getLength();
            for (unsigned int i = 0; i < len && i < 4; ++i) {
                mask |= static_cast<uint32_t>(bytes[i]) << (8U * i);
            }
        } else if (OSNumber *num = OSDynamicCast(OSNumber, result)) {
            mask = num->unsigned32BitValue();
        }
        result->release();
    }

    uuidObj->release();
    revObj->release();
    fnObj->release();
    pkgObj->release();
    return mask;
}

static bool evalDsmFn(IOACPIPlatformDevice *dev, const uint8_t uuid[16], uint32_t rev, uint32_t fn) {
    if (dev == nullptr) {
        return false;
    }
    OSData *uuidObj  = OSData::withBytes(uuid, 16);
    OSNumber *revObj = OSNumber::withNumber(static_cast<unsigned long long>(rev), 32);
    OSNumber *fnObj  = OSNumber::withNumber(static_cast<unsigned long long>(fn), 32);
    OSArray *pkgObj  = OSArray::withCapacity(1);
    if (!uuidObj || !revObj || !fnObj || !pkgObj) {
        if (uuidObj) uuidObj->release();
        if (revObj)  revObj->release();
        if (fnObj)   fnObj->release();
        if (pkgObj)  pkgObj->release();
        return false;
    }

    OSObject *params[4] = { uuidObj, revObj, fnObj, pkgObj };
    OSObject *result = nullptr;
    IOReturn ret = dev->evaluateObject("_DSM", &result, params, 4, 0);
    if (result != nullptr) {
        result->release();
    }
    uuidObj->release();
    revObj->release();
    fnObj->release();
    pkgObj->release();
    return (ret == kIOReturnSuccess);
}

static bool propContainsStr(OSObject *obj, const char *needle) {
    if (obj == nullptr || needle == nullptr || needle[0] == '\0') {
        return false;
    }
    if (OSString *str = OSDynamicCast(OSString, obj)) {
        const char *cstr = str->getCStringNoCopy();
        return (cstr != nullptr && strstr(cstr, needle) != nullptr);
    }
    if (OSData *data = OSDynamicCast(OSData, obj)) {
        const uint8_t *buf = static_cast<const uint8_t *>(data->getBytesNoCopy());
        const size_t len = data->getLength();
        const size_t nlen = strlen(needle);
        if (buf != nullptr && len >= nlen) {
            for (size_t i = 0; i <= len - nlen; ++i) {
                bool eq = true;
                for (size_t j = 0; j < nlen; ++j) {
                    if (buf[i + j] != static_cast<uint8_t>(needle[j])) {
                        eq = false;
                        break;
                    }
                }
                if (eq) {
                    return true;
                }
            }
        }
    }
    if (OSArray *arr = OSDynamicCast(OSArray, obj)) {
        const unsigned int count = arr->getCount();
        for (unsigned int i = 0; i < count; ++i) {
            if (propContainsStr(arr->getObject(i), needle)) {
                return true;
            }
        }
    }
    return false;
}

static IOACPIPlatformDevice *findAcpiDeviceByIds(const char *const *ids,
                                                  size_t nIds,
                                                  const char *const *exactNames,
                                                  size_t nNames) {
    OSDictionary *matching = IOService::serviceMatching("IOACPIPlatformDevice");
    if (matching == nullptr) {
        return nullptr;
    }
    OSIterator *iter = IOService::getMatchingServices(matching);
    matching->release();
    if (iter == nullptr) {
        return nullptr;
    }

    static const char *const kProps[] = { "_HID", "name", "compatible" };

    IOACPIPlatformDevice *found = nullptr;
    while (OSObject *obj = iter->getNextObject()) {
        IOACPIPlatformDevice *acpi = OSDynamicCast(IOACPIPlatformDevice, obj);
        if (acpi == nullptr) {
            continue;
        }
        bool match = false;
        for (const char *prop : kProps) {
            OSObject *val = acpi->getProperty(prop);
            if (val == nullptr) {
                continue;
            }
            for (size_t i = 0; i < nIds; ++i) {
                if (propContainsStr(val, ids[i])) {
                    match = true;
                    break;
                }
            }
            if (match) {
                break;
            }
        }
        if (!match && exactNames != nullptr) {
            const char *name = acpi->getName();
            if (name != nullptr) {
                for (size_t i = 0; i < nNames; ++i) {
                    if (strcmp(name, exactNames[i]) == 0) {
                        match = true;
                        break;
                    }
                }
            }
        }
        if (match) {
            acpi->retain();
            found = acpi;
            break;
        }
    }
    iter->release();
    return found;
}

static IOACPIPlatformDevice *findPepDevice() {
    static const char *const kPepIds[]   = { "AMDI0009", "AMDI0005", "AMDI0007", "PNP0D80" };
    static const char *const kPepNames[] = { "PEP", "PEP_", "PEPD" };
    return findAcpiDeviceByIds(kPepIds, arrsize(kPepIds), kPepNames, arrsize(kPepNames));
}

static IOACPIPlatformDevice *findAmdGpioDevice() {
    static const char *const kGpioIds[]   = { "AMDI0030", "AMD0030" };
    static const char *const kGpioNames[] = { "GPIO" };
    return findAcpiDeviceByIds(kGpioIds, arrsize(kGpioIds), kGpioNames, arrsize(kGpioNames));
}

static IOACPIPlatformDevice *findLidDevice() {
    static const char *const kLidIds[]   = { "PNP0C0D" };
    static const char *const kLidNames[] = { "LID0", "LID", "LID_" };
    return findAcpiDeviceByIds(kLidIds, arrsize(kLidIds), kLidNames, arrsize(kLidNames));
}

static bool evalLidOpen() {
    if (gLidDev == nullptr) {
        return true;
    }
    OSObject *result = nullptr;
    bool open = true;
    if (gLidDev->evaluateObject("_LID", &result, nullptr, 0, 0) == kIOReturnSuccess &&
        result != nullptr) {
        if (OSNumber *num = OSDynamicCast(OSNumber, result)) {
            open = (num->unsigned32BitValue() != 0U);
        }
        result->release();
    } else if (result != nullptr) {
        result->release();
    }
    return open;
}

static uint64_t calibrateTscFreqHz() {
    const uint16_t pmTmr = (gFadt != nullptr && gFadt->pmTimerBlock != 0U && gFadt->pmTimerBlock < 0x10000U)
        ? static_cast<uint16_t>(gFadt->pmTimerBlock)
        : kDefaultPmTmrPort;
    const uint32_t t0 = ioIn32(pmTmr) & kPmTmrMask24;
    const uint64_t r0 = rdtsc64();
    uint32_t dt = 0U;
    for (uint32_t i = 0U; i < 200000U; ++i) {
        dt = (ioIn32(pmTmr) - t0) & kPmTmrMask24;
        if (dt >= 3580U) { // ~1 ms at 3.579545 MHz
            break;
        }
    }
    const uint64_t r1 = rdtsc64();
    if (dt < 1000U || r1 <= r0) {
        return kDefaultTscFreqHz;
    }
    const uint64_t hz = ((r1 - r0) * kPmTmrFreqHz) / static_cast<uint64_t>(dt);
    return clampTscFreqHz(hz);
}

static IOACPIPlatformDevice *findAtkdDevice() {
    OSDictionary *matching = IOService::serviceMatching("IOACPIPlatformDevice");
    if (matching == nullptr) {
        return nullptr;
    }
    OSIterator *iter = IOService::getMatchingServices(matching);
    matching->release();
    if (iter == nullptr) {
        return nullptr;
    }

    IOACPIPlatformDevice *found = nullptr;
    while (OSObject *obj = iter->getNextObject()) {
        IOACPIPlatformDevice *acpi = OSDynamicCast(IOACPIPlatformDevice, obj);
        if (acpi == nullptr) {
            continue;
        }
        OSObject *hid = acpi->getProperty("_HID");
        OSObject *uid = acpi->getProperty("_UID");
        const char *name = acpi->getName();
        const bool isPnpAtk = (hid != nullptr && propContainsStr(hid, "PNP0C14") &&
                               uid != nullptr && propContainsStr(uid, "ATK"));
        const bool isAtk0100 = (hid != nullptr && propContainsStr(hid, "ATK0100"));
        const bool isAtkdName = (name != nullptr && strcmp(name, "ATKD") == 0);
        if (isPnpAtk || isAtk0100 || isAtkdName) {
            acpi->retain();
            found = acpi;
            break;
        }
    }
    iter->release();
    return found;
}

static bool evalAtkdWmnb(uint32_t methodId, uint32_t devId, uint32_t ctrlParam, uint32_t *outVal) {
    if (gAtkdDev == nullptr) {
        return false;
    }
    uint32_t payload[5] = { devId, ctrlParam, 0U, 0U, 0U };
    OSNumber *instObj = OSNumber::withNumber(0ULL, 32);
    OSNumber *methObj = OSNumber::withNumber(static_cast<unsigned long long>(methodId), 32);
    OSData *bufObj    = OSData::withBytes(payload, sizeof(payload));
    if (!instObj || !methObj || !bufObj) {
        if (instObj) instObj->release();
        if (methObj) methObj->release();
        if (bufObj)  bufObj->release();
        return false;
    }

    OSObject *params[3] = { instObj, methObj, bufObj };
    OSObject *result = nullptr;
    const IOReturn rc = gAtkdDev->evaluateObject("WMNB", &result, params, 3, 0);
    bool ok = (rc == kIOReturnSuccess);
    if (result != nullptr) {
        if (OSNumber *num = OSDynamicCast(OSNumber, result)) {
            if (outVal != nullptr) {
                *outVal = num->unsigned32BitValue();
            }
        }
        result->release();
    }
    instObj->release();
    methObj->release();
    bufObj->release();
    return ok;
}

static void evalGpioEvt(uint32_t pin) {
    if (gGpioDev == nullptr) {
        return;
    }
    OSNumber *pinObj = OSNumber::withNumber(static_cast<unsigned long long>(pin), 32);
    if (pinObj == nullptr) {
        return;
    }
    OSObject *params[1] = { pinObj };
    OSObject *result = nullptr;
    (void)gGpioDev->evaluateObject("_EVT", &result, params, 1, 0);
    if (result != nullptr) {
        result->release();
    }
    pinObj->release();
}

static void suspendKbdBacklightIfOn() {
    gKbdBlSaved = false;
    gKbdBlTurnedOff = false;
    gKbdBlDstsRaw = 0U;
    gSavedKbdBlLevel = 0U;
    if (!gCfg.kbdBl || gAtkdDev == nullptr) {
        return;
    }
    uint32_t raw = 0xFFFFFFFFU;
    if (!evalAtkdWmnb(kAsusWmiMethodDsts, kAsusWmiDevIdKbdBacklight, 0U, &raw)) {
        return;
    }
    gKbdBlDstsRaw = raw;
    const KbdBacklightSuspendPlan plan = computeKbdBacklightSuspend(raw);
    if (!plan.shouldTurnOff) {
        return;
    }
    if (evalAtkdWmnb(kAsusWmiMethodDevs, kAsusWmiDevIdKbdBacklight, 0U, nullptr)) {
        gSavedKbdBlLevel = plan.restoreLevel;
        gKbdBlSaved = true;
        gKbdBlTurnedOff = true;
    }
}

static void restoreKbdBacklightIfSaved() {
    if (!gKbdBlSaved || gAtkdDev == nullptr) {
        gKbdBlSaved = false;
        return;
    }
    (void)evalAtkdWmnb(kAsusWmiMethodDevs, kAsusWmiDevIdKbdBacklight, gSavedKbdBlLevel, nullptr);
    gKbdBlSaved = false;
}

static void clearStoppedHpetMatches() {
    if (!gCfg.hpetFix || gHpetVa == nullptr) {
        return;
    }
    if ((gHpetVa[0x10U / 4U] & 1U) != 0U) {
        return; // Never disturb a running HPET
    }
    const uint32_t gcap = gHpetVa[0];
    uint32_t ntim = ((gcap >> 8) & 0x1FU) + 1U;
    if (ntim > 32U) {
        ntim = 32U;
    }
    const uint32_t cntLo = gHpetVa[0xF0U / 4U];
    const uint32_t cntHi = gHpetVa[0xF4U / 4U];
    const uint32_t repl  = (cntLo == 0xFFFFFFFFU) ? 0xFFFFFFFEU : 0xFFFFFFFFU;
    uint32_t fixed = 0U;
    for (uint32_t t = 0U; t < ntim; ++t) {
        const uint32_t base = (0x100U + (t * 0x20U)) / 4U;
        if (base + 3U >= 256U) {
            break;
        }
        const uint32_t cfg = gHpetVa[base];
        if ((cfg & (1U << 2)) != 0U) {
            continue;
        }
        const bool is64 = ((cfg & (1U << 5)) != 0U) && ((cfg & (1U << 8)) == 0U);
        const uint32_t cmpLo = gHpetVa[base + 2U];
        const uint32_t cmpHi = is64 ? gHpetVa[base + 3U] : 0U;
        if (cmpLo == cntLo && (!is64 || cmpHi == cntHi)) {
            gHpetVa[base + 2U] = repl;
            if (is64) {
                gHpetVa[base + 3U] = 0xFFFFFFFFU;
            }
            fixed++;
        }
    }
    if (fixed > 0U) {
        OSSynchronizeIO();
        gHpetFixCount += fixed;
    }
}

static void initSmuLoggingOnce() {
    if (gPmcVa == nullptr) {
        return;
    }

    uint32_t ver = 0;
    if (pmcSendCmd(kSmuMsgGetSmuVersion, 0U, &ver) == kSmuRespOk) {
        gSmuVersion = ver;
        SYSLOG("amds0ix", "SMU FW version %u.%u.%u (raw=0x%08x)",
               (ver >> 16) & 0xFFU, (ver >> 8) & 0xFFU, ver & 0xFFU, ver);
    }

    if (gCfg.noMetrics) {
        return;
    }

    uint32_t constraints = 0;
    if (pmcSendCmd(kSmuMsgGetSupConstraints, 0U, &constraints) == kSmuRespOk) {
        gActiveConstraints = constraints;
    }

    uint32_t dramLo = 0, dramHi = 0;
    const uint32_t rLo = pmcSendCmd(kSmuMsgLogGetDramAddrLo, 0U, &dramLo);
    const uint32_t rHi = pmcSendCmd(kSmuMsgLogGetDramAddrHi, 0U, &dramHi);
    if (rLo != kSmuRespOk || rHi != kSmuRespOk) {
        SYSLOG("amds0ix", "SMU DRAM log address query unsupported (rLo=%u rHi=%u)", rLo, rHi);
        return;
    }

    const uint64_t dramPhys = validateSmuDramPhys(dramLo, dramHi);
    if (dramPhys == 0ULL) {
        SYSLOG("amds0ix", "invalid SMU DRAM log address (lo=0x%08x hi=0x%08x)", dramLo, dramHi);
        return;
    }

    IOMemoryDescriptor *desc = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(dramPhys),
        kSmuDramMapSize,
        kIODirectionInOut);
    if (desc == nullptr) {
        return;
    }
    gSmuMetricsMap = desc->map(kIOMapInhibitCache);
    desc->release();
    if (gSmuMetricsMap == nullptr) {
        return;
    }
    gSmuMetricsVa = reinterpret_cast<volatile uint8_t *>(gSmuMetricsMap->getVirtualAddress());
    SYSLOG("amds0ix", "mapped SMU metrics DRAM phys=0x%llx constraints=0x%08x",
           dramPhys, gActiveConstraints);
}

static bool initPmcMailbox() {
    OSDictionary *matching = IOService::serviceMatching("IOPCIDevice");
    if (matching == nullptr) {
        return false;
    }
    OSIterator *iter = IOService::getMatchingServices(matching);
    matching->release();
    if (iter == nullptr) {
        return false;
    }

    bool ok = false;
    while (OSObject *obj = iter->getNextObject()) {
        IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, obj);
        if (pci == nullptr) {
            continue;
        }
        const uint16_t vendor = pci->configRead16(kIOPCIConfigVendorID);
        if (vendor != kVendorAMD) {
            continue;
        }
        if (pci->getBusNumber() != 0 || pci->getDeviceNumber() != 0 || pci->getFunctionNumber() != 0) {
            continue;
        }

        const uint16_t devId = pci->configRead16(kIOPCIConfigDeviceID);
        if (!isSupportedPmcRootDevice(devId)) {
            SYSLOG("amds0ix", "unsupported AMD PMC root device 1022:%04x; refusing PMC register mapping",
                   devId);
            continue;
        }
        const uint32_t lo = smnRead32(pci, kSmnPmcBaseLo);
        const uint32_t hi = smnRead32(pci, kSmnPmcBaseHi);
        const uint64_t mmioPhys = computePmcMmioPhys(lo, hi);

        if (mmioPhys == 0ULL) {
            SYSLOG("amds0ix", "invalid SMN PMC base (lo=0x%08x hi=0x%08x, dev=0x%04x)", lo, hi, devId);
            break;
        }

        IOMemoryDescriptor *desc = IOMemoryDescriptor::withPhysicalAddress(
            static_cast<IOPhysicalAddress>(mmioPhys),
            kPmcMmioSize,
            kIODirectionInOut);
        if (desc == nullptr) {
            break;
        }
        gPmcMap = desc->map(kIOMapInhibitCache);
        desc->release();
        if (gPmcMap == nullptr) {
            break;
        }
        gPmcVa = reinterpret_cast<volatile uint8_t *>(gPmcMap->getVirtualAddress());

        gMsgReg      = pmcMessageRegisterForDevice(devId);
        gRespReg     = kPhoenixRespReg;
        gArgReg      = kPhoenixArgReg;
        gIdlemaskReg = (devId == kDevStrixRoot) ? kStrixIdlemaskReg : kPhoenixIdlemaskReg;

        SYSLOG("amds0ix", "mapped AMD PMC (pci=1022:%04x phys=0x%llx msg=0x%x idlemask=0x%x)",
               devId, mmioPhys, gMsgReg, gIdlemaskReg);
        initSmuLoggingOnce();
        ok = true;
        break;
    }
    iter->release();
    return ok;
}

static bool publishBootTelemetry();

static inline void recordTrace(uint8_t stage) {
    if (gTraceActive && isValidTraceIndex(gCfg.traceIndex)) {
        cmosExtWrite(gCfg.traceIndex, stage);
        gCurTraceByte = stage;
    }
}

static void scanFreeTraceSlotsOnce() {
    if (gFreeSlotsScanned) {
        return;
    }
    gFreeSlotsScanned = true;
    uint8_t snap[128] {};
    for (uint32_t i = 0U; i < 128U; ++i) {
        snap[i] = cmosExtRead(static_cast<uint8_t>(0x80U + i));
    }
    gFreeTraceCount = formatFreeTraceSlots(snap, gFreeTraceBuf, sizeof(gFreeTraceBuf), 8U);
    SYSLOG("amds0ix", "free CMOS trace slots (%u total): %s",
           gFreeTraceCount, gFreeTraceBuf[0] != '\0' ? gFreeTraceBuf : "none");
}

static void initTraceSlotOnce() {
    if (gTraceInitialized) {
        return;
    }
    if (gCfg.traceIndex == 0U) {
        if (gCfg.debug) {
            gTraceInitialized = true;
            scanFreeTraceSlotsOnce();
        }
        return;
    }
    gTraceInitialized = true;
    scanFreeTraceSlotsOnce();
    if (!isValidTraceIndex(gCfg.traceIndex)) {
        gTraceRefused = true;
        return;
    }
    gPrevTraceByte = cmosExtRead(gCfg.traceIndex);
    if (!isSafeTraceSlotValue(gPrevTraceByte)) {
        gTraceRefused = true;
        SYSLOG("amds0ix", "trace byte 0x%02x refused: non-empty value 0x%02x (in firmware use); free=[%s]",
               gCfg.traceIndex, gPrevTraceByte,
               gFreeTraceBuf[0] != '\0' ? gFreeTraceBuf : "none");
        return;
    }
    cmosExtWrite(gCfg.traceIndex, kTraceBoot);
    const uint8_t readBack = cmosExtRead(gCfg.traceIndex);
    gTraceWriteOk = (readBack == kTraceBoot);
    if (gTraceWriteOk) {
        gTraceActive  = true;
        gCurTraceByte = kTraceBoot;
        SYSLOG("amds0ix", "trace byte 0x%02x armed (prev=0x%02x %s)",
               gCfg.traceIndex, gPrevTraceByte, traceStageName(gPrevTraceByte));
    } else {
        gTraceRefused = true;
        SYSLOG("amds0ix", "trace byte 0x%02x write check FAILED (wrote 0x%02x read 0x%02x)",
               gCfg.traceIndex, kTraceBoot, readBack);
    }
}

static void ensureCpuAndLapicInitOnce() {
    if (gCpuInitDone) {
        return;
    }
    if (isAmdCpu()) {
        const uint64_t cstateMsr = rdmsr64(kMsrAmdCStateAddr);
        const uint16_t ioAddr = static_cast<uint16_t>(cstateMsr & 0xFFFFU);
        if (ioAddr != 0) {
            gCStateBase = ioAddr;
        }
        if (gCfg.overrideCStatePort != 0) {
            gCStateBase = gCfg.overrideCStatePort;
        }

        uint32_t a = 0, b = 0, c = 0, d = 0;
        cpuid4(5, &a, &b, &c, &d);
        gMwaitIbe = ((c & 0x2U) != 0);

        cpuid4(0x80000001U, &a, &b, &c, &d);
        gMwaitxAvail = ((c & kCpuidExtMwaitxBit) != 0U);
    }

    const uint64_t apicBase = rdmsr64(kMsrApicBase);
    gX2apic = ((apicBase & kApicBaseX2Apic) != 0);
    if (!gX2apic && gLapicVa == nullptr) {
        IOMemoryDescriptor *desc = IOMemoryDescriptor::withPhysicalAddress(
            static_cast<IOPhysicalAddress>(kLapicPhysBase),
            kLapicMapSize,
            kIODirectionInOut);
        if (desc != nullptr) {
            gLapicMap = desc->map(kIOMapInhibitCache);
            desc->release();
            if (gLapicMap != nullptr) {
                gLapicVa = reinterpret_cast<volatile uint8_t *>(gLapicMap->getVirtualAddress());
            }
        }
    }
    gCpuInitDone = true;
}

static void discoverNvidiaGpu();

static bool initHardwareStep() {
    uint8_t expectedBusy = 0;
    while (!__atomic_compare_exchange_n(&gInitBusy, &expectedBusy, 1, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        expectedBusy = 0;
        IOSleep(1);
    }

    initTraceSlotOnce();
    ensureCpuAndLapicInitOnce();

    if (gIoapicVa == nullptr) {
        IOMemoryDescriptor *ioapicDesc = IOMemoryDescriptor::withPhysicalAddress(
            static_cast<IOPhysicalAddress>(kIoapicPhysBase),
            kIoapicMapSize,
            kIODirectionInOut);
        if (ioapicDesc != nullptr) {
            gIoapicMap = ioapicDesc->map(kIOMapInhibitCache);
            ioapicDesc->release();
            if (gIoapicMap != nullptr) {
                gIoapicVa = reinterpret_cast<volatile uint8_t *>(gIoapicMap->getVirtualAddress());
                *reinterpret_cast<volatile uint32_t *>(gIoapicVa) = kIoapicRegVer;
                (void)*reinterpret_cast<volatile uint32_t *>(gIoapicVa);
                const uint32_t ver = *reinterpret_cast<volatile uint32_t *>(gIoapicVa + 0x10U);
                gIoapicMaxRedir = (ver >> 16) & 0xFFU;
            }
        }
    }

    if (gFchSscVa == nullptr) {
        IOMemoryDescriptor *fchDesc = IOMemoryDescriptor::withPhysicalAddress(
            static_cast<IOPhysicalAddress>(kFchSscPagePhys),
            kFchSscMapSize,
            kIODirectionInOut);
        if (fchDesc != nullptr) {
            gFchSscMap = fchDesc->map(kIOMapInhibitCache);
            fchDesc->release();
            if (gFchSscMap != nullptr) {
                gFchSscVa = reinterpret_cast<volatile uint8_t *>(gFchSscMap->getVirtualAddress());
            }
        }
    }

    if (gHpetVa == nullptr) {
        IOMemoryDescriptor *hpetDesc = IOMemoryDescriptor::withPhysicalAddress(
            static_cast<IOPhysicalAddress>(kHpetPhysBase),
            kHpetMapSize,
            kIODirectionInOut);
        if (hpetDesc != nullptr) {
            gHpetMap = hpetDesc->map(kIOMapInhibitCache);
            hpetDesc->release();
            if (gHpetMap != nullptr) {
                gHpetVa = reinterpret_cast<volatile uint32_t *>(gHpetMap->getVirtualAddress());
                const uint32_t cap0 = gHpetVa[0];
                if (cap0 == 0xFFFFFFFFU || (cap0 & 0xFFU) == 0U) {
                    gHpetVa = nullptr;
                    gHpetMap->release();
                    gHpetMap = nullptr;
                }
            }
        }
    }

    if (gGpioDev == nullptr) {
        gGpioDev = findAmdGpioDevice();
    }
    if (gFchSscVa != nullptr && gGpioDev != nullptr && !gAmdGpioPresent) {
        gGpioPin0Boot  = *reinterpret_cast<volatile uint32_t *>(gFchSscVa + kAmdGpioPin0Off);
        gGpioPin54Boot = *reinterpret_cast<volatile uint32_t *>(gFchSscVa + kAmdGpioPin54Off);
        gAmdGpioPresent = (gGpioPin0Boot != 0xFFFFFFFFU);
    }

    if (gAtkdDev == nullptr) {
        gAtkdDev = findAtkdDevice();
    }

    if (gLidDev == nullptr) {
        gLidDev = findLidDevice();
    }

    discoverNvidiaGpu();

    if (gMwaitxAvail && !gTscCalibrated) {
        gTscFreqHz = calibrateTscFreqHz();
        gTscCalibrated = true;
    }

    if (!gCfg.noPmc && gPmcVa == nullptr) {
        initPmcMailbox();
    }

    if (!gCfg.noLps0 && gPepDev == nullptr) {
        gPepDev = findPepDevice();
        if (gPepDev != nullptr) {
            const Lps0RevSelection msftSel = selectLps0DsmRevision(
                evalDsmMask(gPepDev, kUuidMsftLps0, 0U),
                evalDsmMask(gPepDev, kUuidMsftLps0, 2U),
                (1U << kMsftFnEntry));
            gMsftMask = msftSel.mask;
            gMsftRev  = msftSel.rev;

            const Lps0RevSelection amdSel = selectLps0DsmRevision(
                evalDsmMask(gPepDev, kUuidAmdLps0, 0U),
                evalDsmMask(gPepDev, kUuidAmdLps0, 2U),
                (1U << kAmdFnEntry));
            gAmdMask = amdSel.mask;
            gAmdRev  = amdSel.rev;

            SYSLOG("amds0ix", "LPS0 PEP=%s msftMask(rev%u)=0x%x amdMask(rev%u)=0x%x",
                   gPepDev->getName(), gMsftRev, gMsftMask, gAmdRev, gAmdMask);
        } else if (gInitAttempts == 0U || gInitAttempts == 14U) {
            SYSLOG("amds0ix", "LPS0 PEP device (AMDI0009/PNP0D80) not found (attempt=%u)",
                   gInitAttempts + 1U);
        }
    }

    const bool pm1WakeReady =
        gFadt != nullptr &&
        gFadt->pm1aEventBlock != 0U &&
        gFadt->pm1aEventBlock < 0x10000U &&
        gFadt->pm1EventLength >= 4U;
    const bool ecWakeReady =
        !gCfg.ecWake ||
        (gFadt != nullptr &&
         gFadt->gpe0Block != 0U &&
         gFadt->gpe0Block < 0x10000U &&
         gFadt->gpe0BlockLength >= 2U);
    const bool wakeSourcesReady = gIoapicVa != nullptr && pm1WakeReady && ecWakeReady;
    const bool haltReady = gPmHaltRouted && (gX2apic || gLapicVa != nullptr);
    const bool apReady   = gPmRegistered || (gCpuHaltStateOff != 0U);
    const bool prerequisitesReady = areS0ixPrerequisitesReady(
        gCpuInitDone, wakeSourcesReady, haltReady, gAcpiRouted,
        gCfg.apC3, apReady,
        gCfg.noPmc, gPmcVa != nullptr, gCfg.noLps0, gPepDev != nullptr);
    __atomic_store_n(&gHwReady, static_cast<uint8_t>(prerequisitesReady ? 2U : 1U), __ATOMIC_RELEASE);
    const bool telOk = publishBootTelemetry();
    const bool complete = prerequisitesReady && telOk;

    if (complete || gInitAttempts == 0U) {
        const uint32_t fadtFlags = (gFadt != nullptr) ? gFadt->flags : 0U;
        const bool pmTmr32 = ((fadtFlags & kFadtFlagTmrValExt) != 0U);
        SYSLOG("amds0ix", "hw init step (attempt=%u complete=%d): cstate=0x%x mode=%u mwait_ibe=%d mwaitx=%d tscMhz=%llu x2apic=%d pmReg=%d apC3=%d haltOff=0x%x ioapic=%d fch=%d hpet=%d amdGpio=%d(p0=0x%08x,p54=0x%08x) lid=%d atkd=%d pmc=%d metrics=%d pep=%s actions=%d d3Unbound=%d d3Igfx=%d d3NvAudio=%d rtcWake=%d strictWake=%d gpioWake=%d tmrWake=%d tmr32=%d testMs=%u",
               gInitAttempts + 1U, complete ? 1 : 0, gCStateBase, static_cast<unsigned>(gCfg.mode),
               gMwaitIbe ? 1 : 0, gMwaitxAvail ? 1 : 0,
               static_cast<unsigned long long>(gTscFreqHz / 1000000ULL),
               gX2apic ? 1 : 0, gPmRegistered ? 1 : 0, gCfg.apC3 ? 1 : 0, gCpuHaltStateOff,
               (gIoapicVa != nullptr) ? 1 : 0,
               (gFchSscVa != nullptr) ? 1 : 0,
               (gHpetVa != nullptr) ? 1 : 0,
               gAmdGpioPresent ? 1 : 0, gGpioPin0Boot, gGpioPin54Boot,
               (gLidDev != nullptr) ? 1 : 0,
               (gAtkdDev != nullptr) ? 1 : 0,
               (gPmcVa != nullptr) ? 1 : 0, (gSmuMetricsVa != nullptr) ? 1 : 0,
               gPepDev != nullptr ? gPepDev->getName() : "none",
               gPlatformActionsRegistered ? 1 : 0,
               gCfg.d3Unbound ? 1 : 0, gCfg.d3Igfx ? 1 : 0, gCfg.d3NvidiaAudio ? 1 : 0,
               gCfg.rtcWake ? 1 : 0, gCfg.strictWake ? 1 : 0, gCfg.gpioWake ? 1 : 0,
               gCfg.tmrWake ? 1 : 0, pmTmr32 ? 1 : 0, gCfg.testMs);
    }

    __atomic_store_n(&gInitBusy, 0, __ATOMIC_RELEASE);
    return complete;
}

static void deferredInitCallback(thread_call_param_t, thread_call_param_t) {
    if (__atomic_load_n(&gInitStopped, __ATOMIC_ACQUIRE)) {
        return;
    }
    const bool done = initHardwareStep();
    if (!done && !__atomic_load_n(&gInitStopped, __ATOMIC_ACQUIRE) &&
        ++gInitAttempts < 15U && gInitCall != nullptr) {
        uint64_t deadline = 0;
        clock_interval_to_deadline(2000, kMillisecondScale, &deadline);
        thread_call_enter_delayed(gInitCall, deadline);
    }
}

// -----------------------------------------------------------------------------
// Unbound PCIe D3hot Power Management (IPU, USB4 NHI, ACP, unused Audio)
// & LPS0 Entry / Exit + Wake Telemetry Publication (interrupts enabled)
// -----------------------------------------------------------------------------

static void discoverNvidiaGpu() {
    if (gNvGpu.found) {
        return;
    }
    OSDictionary *matching = IOService::serviceMatching("IOPCIDevice");
    if (matching == nullptr) {
        return;
    }
    OSIterator *iter = IOService::getMatchingServices(matching);
    matching->release();
    if (iter == nullptr) {
        return;
    }

    while (OSObject *obj = iter->getNextObject()) {
        IOPCIDevice *dev = OSDynamicCast(IOPCIDevice, obj);
        if (dev == nullptr) {
            continue;
        }
        const uint32_t id = dev->configRead32(kIOPCIConfigVendorID);
        const uint16_t vid = static_cast<uint16_t>(id & 0xFFFFU);
        const uint16_t did = static_cast<uint16_t>(id >> 16);
        const uint32_t classCode24 = dev->configRead32(kIOPCIConfigClassCode) >> 8;
        if (!isNvidiaGpuPciDevice(classCode24, vid)) {
            continue;
        }
        UInt8 pmCap = 0;
        UInt8 pcieCap = 0;
        (void)dev->findPCICapability(kPciCapIdPm, &pmCap);
        (void)dev->findPCICapability(kPciCapIdPcie, &pcieCap);
        gNvGpu.found   = true;
        gNvGpu.bus     = dev->getBusNumber();
        gNvGpu.slot    = dev->getDeviceNumber();
        gNvGpu.func    = dev->getFunctionNumber();
        gNvGpu.vid     = vid;
        gNvGpu.did     = did;
        gNvGpu.pmCap   = pmCap;
        gNvGpu.pcieCap = pcieCap;
        gNvGpu.cmdBoot = dev->configRead16(kIOPCIConfigCommand);
        if (pmCap != 0U) {
            gNvGpu.pmcsrBoot = dev->configRead16(static_cast<UInt8>(pmCap + 4U));
        }
        if (pcieCap != 0U) {
            const uint32_t devCap = dev->configRead32(static_cast<UInt8>(pcieCap + 4U));
            gNvGpu.flrSupported = isPciFlrSupported(devCap);
        }
        snprintf(gNvGpuBdfBuf, sizeof(gNvGpuBdfBuf), "%02x:%02x.%x",
                 gNvGpu.bus, gNvGpu.slot, gNvGpu.func);
        break;
    }
    iter->release();

    if (!gNvGpu.found) {
        return;
    }

    // Check sibling function 1 (e.g. 01:00.1 AD107 HDMI Audio) via direct CF8/CFC.
    const uint8_t sibFn = static_cast<uint8_t>((gNvGpu.func == 0U) ? 1U : 0U);
    const uint32_t sibId = pciCfgRead32(gNvGpu.bus, gNvGpu.slot, sibFn, 0x00U);
    const uint16_t sibVid = static_cast<uint16_t>(sibId & 0xFFFFU);
    const uint16_t sibDid = static_cast<uint16_t>(sibId >> 16);
    if (sibVid == kVendorNVIDIA && sibDid != 0xFFFFU) {
        // Walk PCI capability list in standard 0x00..0xFF space for CapID 0x01 (PM).
        const uint16_t sts = pciCfgRead16(gNvGpu.bus, gNvGpu.slot, sibFn, 0x06U);
        if ((sts & 0x0010U) != 0U) {
            uint8_t ptr = static_cast<uint8_t>(pciCfgRead16(gNvGpu.bus, gNvGpu.slot, sibFn, 0x34U) & 0xFCU);
            for (uint32_t steps = 0U; ptr >= 0x40U && steps < 48U; ++steps) {
                const uint16_t capHdr = pciCfgRead16(gNvGpu.bus, gNvGpu.slot, sibFn, ptr);
                const uint8_t capId = static_cast<uint8_t>(capHdr & 0xFFU);
                if (capId == kPciCapIdPm) {
                    gNvGpu.audioFound     = true;
                    gNvGpu.audioFunc      = sibFn;
                    gNvGpu.audioDid       = sibDid;
                    gNvGpu.audioPmCap     = ptr;
                    gNvGpu.audioPmcsrBoot = pciCfgRead16(gNvGpu.bus, gNvGpu.slot, sibFn, static_cast<uint8_t>(ptr + 4U));
                    break;
                }
                const uint8_t next = static_cast<uint8_t>((capHdr >> 8) & 0xFCU);
                if (next == ptr || next == 0U) {
                    break;
                }
                ptr = next;
            }
        }
    }

    // Discover parent root port on bus 0 whose secondary bus == gNvGpu.bus (e.g. 00:01.1 GPP0).
    for (uint8_t slot = 0U; slot < 32U && !gNvGpu.rpFound; ++slot) {
        for (uint8_t fn = 0U; fn < 8U && !gNvGpu.rpFound; ++fn) {
            const uint32_t rId = pciCfgRead32(0U, slot, fn, 0x00U);
            const uint16_t rVid = static_cast<uint16_t>(rId & 0xFFFFU);
            const uint16_t rDid = static_cast<uint16_t>(rId >> 16);
            if (rVid == 0xFFFFU || rVid == 0x0000U) {
                if (fn == 0U) {
                    break;
                }
                continue;
            }
            const uint32_t hdr = pciCfgRead32(0U, slot, fn, 0x0CU);
            const uint8_t hdrType = static_cast<uint8_t>((hdr >> 16) & 0x7FU);
            if (hdrType == 0x01U) {
                const uint32_t busNum = pciCfgRead32(0U, slot, fn, 0x18U);
                const uint8_t secBus = static_cast<uint8_t>((busNum >> 8) & 0xFFU);
                if (secBus == gNvGpu.bus) {
                    gNvGpu.rpFound = true;
                    gNvGpu.rpBus   = 0U;
                    gNvGpu.rpSlot  = slot;
                    gNvGpu.rpFunc  = fn;
                    gNvGpu.rpVid   = rVid;
                    gNvGpu.rpDid   = rDid;
                    gNvGpu.rpIsPhoenixGpp0 = isPhoenixGpp0RootPort(rVid, rDid, 0U, slot, fn);
                    const uint16_t rSts = pciCfgRead16(0U, slot, fn, 0x06U);
                    if ((rSts & 0x0010U) != 0U) {
                        uint8_t ptr = static_cast<uint8_t>(pciCfgRead16(0U, slot, fn, 0x34U) & 0xFCU);
                        for (uint32_t steps = 0U; ptr >= 0x40U && steps < 48U; ++steps) {
                            const uint16_t capHdr = pciCfgRead16(0U, slot, fn, ptr);
                            const uint8_t capId = static_cast<uint8_t>(capHdr & 0xFFU);
                            if (capId == kPciCapIdPm && gNvGpu.rpPmCap == 0U) {
                                gNvGpu.rpPmCap = ptr;
                            } else if (capId == kPciCapIdPcie && gNvGpu.rpPcieCap == 0U) {
                                gNvGpu.rpPcieCap = ptr;
                            }
                            const uint8_t next = static_cast<uint8_t>((capHdr >> 8) & 0xFCU);
                            if (next == ptr || next == 0U) {
                                break;
                            }
                            ptr = next;
                        }
                    }
                }
            }
            if (fn == 0U && ((hdr >> 16) & 0x80U) == 0U) {
                break;
            }
        }
    }

    if (gFchSscVa != nullptr) {
        gNvGpu.perstGpioBoot = *reinterpret_cast<volatile uint32_t *>(gFchSscVa + kAmdGpioPin40Off);
        gNvGpu.pwokGpioBoot  = *reinterpret_cast<volatile uint32_t *>(gFchSscVa + kAmdGpioPin154Off);
    }

    SYSLOG("amds0ix", "NVIDIA GPU %s (%04x:%04x) pmCap=0x%02x pmcsr=0x%04x(noSoftRst=%d) pcieCap=0x%02x flr=%d audio=%d(0x%04x) rp=%d(%02x:%02x.%x,%04x:%04x,gpp0=%d) gpio40=0x%08x pwok=0x%08x mode=%s",
           gNvGpuBdfBuf, gNvGpu.vid, gNvGpu.did, gNvGpu.pmCap, gNvGpu.pmcsrBoot,
           (gNvGpu.pmcsrBoot & kPciPmcsrNoSoftRst) != 0U ? 1 : 0,
           gNvGpu.pcieCap, gNvGpu.flrSupported ? 1 : 0,
           gNvGpu.audioFound ? 1 : 0, gNvGpu.audioDid,
           gNvGpu.rpFound ? 1 : 0, gNvGpu.rpBus, gNvGpu.rpSlot, gNvGpu.rpFunc,
           gNvGpu.rpVid, gNvGpu.rpDid, gNvGpu.rpIsPhoenixGpp0 ? 1 : 0,
           gNvGpu.perstGpioBoot, gNvGpu.pwokGpioBoot,
           nvGpuPmModeName(gCfg.nvGpuPm));
}

static void suspendNvidiaGpuPm() {
    gNvGpu.enteredD3 = false;
    gNvGpu.audioEnteredD3 = false;
    gNvGpu.perstAsserted = false;
    gLastSummary.nvGpuPmcsrBefore = 0U;
    gLastSummary.nvGpuPmcsrSleep  = 0U;
    gLastSummary.nvGpuPmcsrWake   = 0U;
    gLastSummary.nvGpuCmdWake     = 0U;
    gLastSummary.nvGpuVendorWake  = 0U;
    gLastSummary.nvGpuFlrDone     = false;
    gLastSummary.nvGpuFlrWaitMs   = 0U;
    gLastSummary.nvGpuPerstDone   = false;
    gLastSummary.nvGpuPerstWaitMs = 0U;
    gLastSummary.nvGpuDxioDownOk  = false;
    gLastSummary.nvGpuDxioUpOk    = false;
    gLastSummary.nvGpuLcBefore    = 0U;
    gLastSummary.nvGpuLcSleep     = 0U;
    gLastSummary.nvGpuLcWake      = 0U;

    if (!gNvGpu.found || gNvGpu.pmCap == 0U) {
        return;
    }
    const uint16_t vid = pciCfgRead16(gNvGpu.bus, gNvGpu.slot, gNvGpu.func, 0x00U);
    if (vid != kVendorNVIDIA) {
        return;
    }
    const uint16_t pmcsrBefore = pciCfgRead16(gNvGpu.bus, gNvGpu.slot, gNvGpu.func,
                                              static_cast<uint8_t>(gNvGpu.pmCap + 4U));
    gLastSummary.nvGpuPmcsrBefore = pmcsrBefore;
    gLastSummary.nvGpuPmcsrSleep  = pmcsrBefore;
    if (pmcsrBefore == 0xFFFFU || gCfg.nvGpuPm == NvGpuPmMode::Off) {
        return;
    }

    // Put sibling audio function in D3hot first (if present) so the whole slot can enter L1/D3.
    if (gNvGpu.audioFound && gNvGpu.audioPmCap != 0U) {
        const uint16_t aVid = pciCfgRead16(gNvGpu.bus, gNvGpu.slot, gNvGpu.audioFunc, 0x00U);
        if (aVid == kVendorNVIDIA) {
            const uint16_t aPmcsr = pciCfgRead16(gNvGpu.bus, gNvGpu.slot, gNvGpu.audioFunc,
                                                 static_cast<uint8_t>(gNvGpu.audioPmCap + 4U));
            if (aPmcsr != 0xFFFFU) {
                gNvGpu.audioOrigPmcsr = aPmcsr;
                pciCfgWrite16(gNvGpu.bus, gNvGpu.slot, gNvGpu.audioFunc,
                              static_cast<uint8_t>(gNvGpu.audioPmCap + 4U),
                              computeD3HotPmcsr(aPmcsr));
                gNvGpu.audioEnteredD3 = true;
            }
        }
    }

    gNvGpu.origPmcsr = pmcsrBefore;
    pciCfgWrite16(gNvGpu.bus, gNvGpu.slot, gNvGpu.func,
                  static_cast<uint8_t>(gNvGpu.pmCap + 4U),
                  computeD3HotPmcsr(pmcsrBefore));
    IODelay(10000); // 10 ms PCIe spec D3hot settle
    gNvGpu.enteredD3 = true;
    gLastSummary.nvGpuPmcsrSleep = pciCfgRead16(gNvGpu.bus, gNvGpu.slot, gNvGpu.func,
                                                static_cast<uint8_t>(gNvGpu.pmCap + 4U));

    // Opt-in fundamental PERST# + GPP0 L2/L3 + DXIO power-down (GC6I/DL23 sequence; never touches PWEN/PWOK).
    if (gCfg.nvGpuPm == NvGpuPmMode::Perst &&
        gNvGpu.rpIsPhoenixGpp0 &&
        gNvGpu.rpPcieCap != 0U &&
        gFchSscVa != nullptr) {
        volatile uint32_t *gpio40Ptr = reinterpret_cast<volatile uint32_t *>(gFchSscVa + kAmdGpioPin40Off);
        const uint32_t curGpio40 = *gpio40Ptr;
        if (isAmdGpioPerstSafeToPulse(curGpio40)) {
            gLastSummary.nvGpuLcBefore = static_cast<uint8_t>(
                smnRead32Direct(kPciSmnIndexReg, kPciSmnDataReg, kSmnGpp0LcState0) & kSmnGpp0LcStateMask);

            const uint8_t slotCtlReg = static_cast<uint8_t>(gNvGpu.rpPcieCap + 0x18U);
            const uint8_t devCtl2Reg = static_cast<uint8_t>(gNvGpu.rpPcieCap + 0x28U);
            gNvGpu.origRpSlotCtl = pciCfgRead16(gNvGpu.rpBus, gNvGpu.rpSlot, gNvGpu.rpFunc, slotCtlReg);
            gNvGpu.origRpDevCtl2 = pciCfgRead16(gNvGpu.rpBus, gNvGpu.rpSlot, gNvGpu.rpFunc, devCtl2Reg);
            gNvGpu.origRpCmd     = pciCfgRead16(gNvGpu.rpBus, gNvGpu.rpSlot, gNvGpu.rpFunc, 0x04U);
            if (gNvGpu.rpPmCap != 0U) {
                gNvGpu.origRpPmcsr = pciCfgRead16(gNvGpu.rpBus, gNvGpu.rpSlot, gNvGpu.rpFunc,
                                                  static_cast<uint8_t>(gNvGpu.rpPmCap + 4U));
            }

            // Suppress GPP0 HotPlug/DLLSC/PDC interrupts before taking the link down.
            pciCfgWrite16(gNvGpu.rpBus, gNvGpu.rpSlot, gNvGpu.rpFunc, slotCtlReg,
                          static_cast<uint16_t>(gNvGpu.origRpSlotCtl & kPciExpSlotCtlMaskHp));

            // PME_Turn_Off broadcast + wait for L23_READY (SSDT_9 M402, strictly bounded).
            const uint32_t orig84 = pciCfgRead32(0U, 0U, 0U, kPciNbPmeTurnOffReg);
            const uint32_t base84 = computePmeTurnOffBase(orig84, gNvGpu.rpSlot, gNvGpu.rpFunc);
            pciCfgWrite32(0U, 0U, 0U, kPciNbPmeTurnOffReg, base84 | 0x0100U);
            pciCfgWrite32(0U, 0U, 0U, kPciNbPmeTurnOffReg, base84 | 0x0300U);
            for (uint32_t i = 0U; i < 2000U; ++i) {
                if ((pciCfgRead32(0U, 0U, 0U, kPciNbPmeTurnOffReg) & 0x0400U) != 0U) {
                    break;
                }
                IODelay(100);
            }
            for (uint32_t i = 0U; i < 2000U; ++i) {
                const uint32_t lc = smnRead32Direct(kPciSmnIndexReg, kPciSmnDataReg, kSmnGpp0LcState0);
                if ((lc & kSmnGpp0LcStateMask) == kSmnGpp0LcL23) {
                    break;
                }
                IODelay(100);
            }
            pciCfgWrite32(0U, 0U, 0U, kPciNbPmeTurnOffReg, base84 | 0x0100U);
            gLastSummary.nvGpuLcSleep = static_cast<uint8_t>(
                smnRead32Direct(kPciSmnIndexReg, kPciSmnDataReg, kSmnGpp0LcState0) & kSmnGpp0LcStateMask);

            // DXIO lane 0 power-down (direct bounded equivalent of ALIB(0x12, 0x09)).
            gLastSummary.nvGpuDxioDownOk = sendDxioPciePowerCmd(0U, kDxioOpPowerDown);
            for (uint32_t ms = 0U; ms < 30U; ++ms) {
                IODelay(1000);
            }

            // Assert PERST# LOW via FCH GPIO 40 (matches SSDT_4 GC6I M010(REST, Zero)).
            gNvGpu.origPerstGpio = curGpio40;
            *gpio40Ptr = computeAmdGpioOutputVal(curGpio40, false);
            (void)*gpio40Ptr;
            gNvGpu.perstAsserted = true;
            for (uint32_t ms = 0U; ms < 10U; ++ms) {
                IODelay(1000);
            }
        }
    }
}

static void resumeNvidiaGpuPm() {
    if (!gNvGpu.found || gNvGpu.pmCap == 0U) {
        return;
    }

    if (gNvGpu.perstAsserted && gFchSscVa != nullptr && gNvGpu.rpPcieCap != 0U) {
        volatile uint32_t *gpio40Ptr = reinterpret_cast<volatile uint32_t *>(gFchSscVa + kAmdGpioPin40Off);
        // Deassert PERST# HIGH (matches SSDT_4 GC6O/PON M010(REST, One)) + 100 ms reset settle.
        *gpio40Ptr = computeAmdGpioOutputVal(gNvGpu.origPerstGpio, true);
        (void)*gpio40Ptr;
        gNvGpu.perstAsserted = false;
        for (uint32_t ms = 0U; ms < 100U; ++ms) {
            IODelay(1000);
        }

        // DXIO lane 0 power-up / retrain (direct bounded equivalent of ALIB(0x13, 0x09)).
        gLastSummary.nvGpuDxioUpOk = sendDxioPciePowerCmd(0U, kDxioOpPowerUp);

        // Wait for GPP0 Link Active (DLLLA) and SMN PCIE_LC_STATE0 == L0 (0x10), bounded 500 ms.
        const uint8_t devStaReg  = static_cast<uint8_t>(gNvGpu.rpPcieCap + 0x0AU);
        const uint8_t linkStaReg = static_cast<uint8_t>(gNvGpu.rpPcieCap + 0x12U);
        const uint8_t slotCtlReg = static_cast<uint8_t>(gNvGpu.rpPcieCap + 0x18U);
        const uint8_t slotStaReg = static_cast<uint8_t>(gNvGpu.rpPcieCap + 0x1AU);
        const uint8_t devCtl2Reg = static_cast<uint8_t>(gNvGpu.rpPcieCap + 0x28U);
        uint32_t waitedMs = 100U;
        for (uint32_t i = 0U; i < 5000U; ++i) {
            const uint16_t linkSta = pciCfgRead16(gNvGpu.rpBus, gNvGpu.rpSlot, gNvGpu.rpFunc, linkStaReg);
            const uint32_t lc = smnRead32Direct(kPciSmnIndexReg, kPciSmnDataReg, kSmnGpp0LcState0);
            if (isPcieLinkUpL0(linkSta, lc)) {
                break;
            }
            IODelay(100);
            if ((i % 10U) == 9U) {
                waitedMs++;
            }
        }

        // TPV2() / M403(0, 1, 1, 0): clear SMN 0x11140280 bit 22.
        const uint32_t lcCntl = smnRead32Direct(kPciSmnIndexReg, kPciSmnDataReg, kSmnGpp0LcCntl);
        smnWrite32Direct(kPciSmnIndexReg, kPciSmnDataReg, kSmnGpp0LcCntl, lcCntl & ~kSmnGpp0LcCntlBit22);

        // Ensure GPP0 is in D0 with IO/MEM/BME enabled, clear latched PDC/CED, restore LTR & SlotCtl.
        if (gNvGpu.rpPmCap != 0U) {
            const uint16_t rpPmcsr = pciCfgRead16(gNvGpu.rpBus, gNvGpu.rpSlot, gNvGpu.rpFunc,
                                                  static_cast<uint8_t>(gNvGpu.rpPmCap + 4U));
            if (rpPmcsr != 0xFFFFU && (rpPmcsr & kPciPmcsrStateMask) != 0U) {
                pciCfgWrite16(gNvGpu.rpBus, gNvGpu.rpSlot, gNvGpu.rpFunc,
                              static_cast<uint8_t>(gNvGpu.rpPmCap + 4U),
                              computePmcsrForState(rpPmcsr, 0U));
            }
        }
        const uint16_t rpCmd = pciCfgRead16(gNvGpu.rpBus, gNvGpu.rpSlot, gNvGpu.rpFunc, 0x04U);
        pciCfgWrite16(gNvGpu.rpBus, gNvGpu.rpSlot, gNvGpu.rpFunc, 0x04U,
                      static_cast<uint16_t>(rpCmd | gNvGpu.origRpCmd | kPciCmdEnableAll));
        pciCfgWrite16(gNvGpu.rpBus, gNvGpu.rpSlot, gNvGpu.rpFunc, slotStaReg, kPciExpSlotStaPdc);
        pciCfgWrite16(gNvGpu.rpBus, gNvGpu.rpSlot, gNvGpu.rpFunc, devStaReg, kPciExpDevStaCed);
        pciCfgWrite16(gNvGpu.rpBus, gNvGpu.rpSlot, gNvGpu.rpFunc, devCtl2Reg, gNvGpu.origRpDevCtl2);
        pciCfgWrite16(gNvGpu.rpBus, gNvGpu.rpSlot, gNvGpu.rpFunc, slotCtlReg, gNvGpu.origRpSlotCtl);

        // Poll 01:00.0 Vendor ID == 0x10DE (not 0xFFFF / CRS 0x0001), bounded to 1000 ms.
        uint16_t vidPost = pciCfgRead16(gNvGpu.bus, gNvGpu.slot, gNvGpu.func, 0x00U);
        while (!isPciVendorReadyAfterReset(vidPost, kVendorNVIDIA) && waitedMs < 1500U) {
            for (uint32_t k = 0U; k < 10U; ++k) {
                IODelay(1000);
            }
            waitedMs += 10U;
            vidPost = pciCfgRead16(gNvGpu.bus, gNvGpu.slot, gNvGpu.func, 0x00U);
        }

        gLastSummary.nvGpuLcWake = static_cast<uint8_t>(
            smnRead32Direct(kPciSmnIndexReg, kPciSmnDataReg, kSmnGpp0LcState0) & kSmnGpp0LcStateMask);
        gLastSummary.nvGpuPerstWaitMs = waitedMs;
        gLastSummary.nvGpuPerstDone = isPciVendorReadyAfterReset(vidPost, kVendorNVIDIA);
        // PERST# already cold-reset 01:00.0 + 01:00.1 to D0; skip D3hot->D0 write.
        gNvGpu.enteredD3 = false;
        gNvGpu.audioEnteredD3 = false;
    }

    if (gNvGpu.enteredD3) {
        pciCfgWrite16(gNvGpu.bus, gNvGpu.slot, gNvGpu.func,
                      static_cast<uint8_t>(gNvGpu.pmCap + 4U),
                      computePmcsrForState(gNvGpu.origPmcsr, 0U));
        if (gNvGpu.audioEnteredD3 && gNvGpu.audioPmCap != 0U) {
            pciCfgWrite16(gNvGpu.bus, gNvGpu.slot, gNvGpu.audioFunc,
                          static_cast<uint8_t>(gNvGpu.audioPmCap + 4U),
                          computePmcsrForState(gNvGpu.audioOrigPmcsr, 0U));
        }
        IODelay(10000); // Mandatory 10 ms PCIe D3hot -> D0 recovery delay
        gNvGpu.enteredD3 = false;
        gNvGpu.audioEnteredD3 = false;
    }

    // Opt-in PCIe Function Level Reset (FLR) before IOPCIFamily restores GFX0 config & NVRM resumes.
    if (gCfg.nvGpuPm == NvGpuPmMode::D3HotFlr && gNvGpu.pcieCap != 0U && gNvGpu.flrSupported) {
        const uint16_t vidPre = pciCfgRead16(gNvGpu.bus, gNvGpu.slot, gNvGpu.func, 0x00U);
        if (vidPre == kVendorNVIDIA) {
            const uint16_t cmd = pciCfgRead16(gNvGpu.bus, gNvGpu.slot, gNvGpu.func, 0x04U);
            pciCfgWrite16(gNvGpu.bus, gNvGpu.slot, gNvGpu.func, 0x04U, clearPciCmdBusMaster(cmd));

            const uint8_t devStaReg = static_cast<uint8_t>(gNvGpu.pcieCap + 0x0AU);
            for (uint32_t ms = 0U; ms < 100U; ++ms) {
                const uint16_t devSta = pciCfgRead16(gNvGpu.bus, gNvGpu.slot, gNvGpu.func, devStaReg);
                if ((devSta & kPciExpDevStaTrp) == 0U) {
                    break;
                }
                IODelay(1000);
            }

            const uint8_t devCtlReg = static_cast<uint8_t>(gNvGpu.pcieCap + 0x08U);
            const uint16_t devCtl = pciCfgRead16(gNvGpu.bus, gNvGpu.slot, gNvGpu.func, devCtlReg);
            pciCfgWrite16(gNvGpu.bus, gNvGpu.slot, gNvGpu.func, devCtlReg, computeFlrDevCtl(devCtl));

            // PCIe Base Spec §6.6.2: wait at least 100 ms after initiating FLR
            for (uint32_t ms = 0U; ms < 100U; ++ms) {
                IODelay(1000);
            }
            uint32_t waitedMs = 100U;
            uint16_t vidPost = pciCfgRead16(gNvGpu.bus, gNvGpu.slot, gNvGpu.func, 0x00U);
            while (!isPciVendorReadyAfterReset(vidPost, kVendorNVIDIA) && waitedMs < 1000U) {
                for (uint32_t k = 0U; k < 10U; ++k) {
                    IODelay(1000);
                }
                waitedMs += 10U;
                vidPost = pciCfgRead16(gNvGpu.bus, gNvGpu.slot, gNvGpu.func, 0x00U);
            }
            gLastSummary.nvGpuFlrWaitMs = waitedMs;
            gLastSummary.nvGpuFlrDone = isPciVendorReadyAfterReset(vidPost, kVendorNVIDIA);
        }
    }

    gLastSummary.nvGpuVendorWake = pciCfgRead16(gNvGpu.bus, gNvGpu.slot, gNvGpu.func, 0x00U);
    gLastSummary.nvGpuCmdWake    = pciCfgRead16(gNvGpu.bus, gNvGpu.slot, gNvGpu.func, 0x04U);
    gLastSummary.nvGpuPmcsrWake  = pciCfgRead16(gNvGpu.bus, gNvGpu.slot, gNvGpu.func,
                                                static_cast<uint8_t>(gNvGpu.pmCap + 4U));
}

static void restoreUnboundPciD3() {
    if (gD3SavedCount == 0U) {
        return;
    }
    for (uint32_t i = 0; i < gD3SavedCount; ++i) {
        SavedD3Pci &e = gD3Saved[i];
        if (e.dev != nullptr) {
            const uint16_t origState = e.origPmcsr & kPciPmcsrStateMask;
            if (origState == kPciPmcsrD3Hot) {
                e.dev->configWrite16(e.pmCap + 4U, computeRestorePmcsr(e.origPmcsr));
            } else {
                e.dev->configWrite16(e.pmCap + 4U, computePmcsrForState(e.origPmcsr, 0U));
                IODelay(10000); // Mandatory per-device D3hot -> D0 recovery delay
                if (e.saveFullHeader && e.dev->configRead32(kIOPCIConfigBaseAddress0) != e.savedHdr[4]) {
                    for (uint32_t reg = 4U; reg < 10U; ++reg) {
                        e.dev->configWrite32(static_cast<UInt8>(reg * 4U), e.savedHdr[reg]);
                    }
                    e.dev->configWrite16(kIOPCIConfigCommand, e.savedCmd);
                }
                if (origState != 0U) {
                    e.dev->configWrite16(e.pmCap + 4U, computeRestorePmcsr(e.origPmcsr));
                }
            }
            e.dev->release();
        }
        e = SavedD3Pci{};
    }
    gD3SavedCount = 0U;
}

static void enterUnboundPciD3() {
    gD3SummaryBuf[0] = '\0';
    if (!gCfg.d3Unbound) {
        return;
    }
    if (gD3SavedCount > 0U) {
        restoreUnboundPciD3();
    }

    OSDictionary *matching = IOService::serviceMatching("IOPCIDevice");
    if (matching == nullptr) {
        return;
    }
    OSIterator *iter = IOService::getMatchingServices(matching);
    matching->release();
    if (iter == nullptr) {
        return;
    }

    size_t pos = 0U;
    while (OSObject *obj = iter->getNextObject()) {
        if (gD3SavedCount >= kMaxD3Saved) {
            break;
        }
        IOPCIDevice *dev = OSDynamicCast(IOPCIDevice, obj);
        if (dev == nullptr) {
            continue;
        }
        const bool hasClient = (dev->getClient() != nullptr);
        const uint32_t id = dev->configRead32(kIOPCIConfigVendorID);
        const uint16_t vid = static_cast<uint16_t>(id & 0xFFFFU);
        const uint16_t did = static_cast<uint16_t>(id >> 16);
        const uint32_t classCode24 = dev->configRead32(kIOPCIConfigClassCode) >> 8;

        UInt8 pmCap = 0;
        const bool hasPmCap = (dev->findPCICapability(kIOPCIPowerManagementCapability, &pmCap) != 0 && pmCap != 0);
        if (!shouldPutUnboundPciInD3(classCode24, vid, did, hasClient, hasPmCap,
                                     gCfg.d3Igfx, gCfg.d3NvidiaAudio)) {
            continue;
        }

        const uint16_t origPmcsr = dev->configRead16(pmCap + 4U);
        if (origPmcsr == 0xFFFFU) {
            continue;
        }

        dev->retain();
        SavedD3Pci &slot = gD3Saved[gD3SavedCount++];
        slot.dev       = dev;
        slot.pmCap     = pmCap;
        slot.origPmcsr = origPmcsr;
        slot.bus       = dev->getBusNumber();
        slot.slot      = dev->getDeviceNumber();
        slot.func      = dev->getFunctionNumber();
        slot.vid       = vid;
        slot.did       = did;
        slot.saveFullHeader = (vid == kVendorAMDGraphics && did == kDevPhoenixIgfx);
        if (slot.saveFullHeader) {
            slot.savedCmd = dev->configRead16(kIOPCIConfigCommand);
            for (uint32_t reg = 0U; reg < 16U; ++reg) {
                slot.savedHdr[reg] = dev->configRead32(static_cast<UInt8>(reg * 4U));
            }
        }

        if ((origPmcsr & kPciPmcsrStateMask) != kPciPmcsrD3Hot ||
            (origPmcsr & (kPciPmcsrPmeEn | kPciPmcsrPmeSts)) != 0U) {
            dev->configWrite16(pmCap + 4U, computeD3HotPmcsr(origPmcsr));
        }

        if (pos + 24U < sizeof(gD3SummaryBuf)) {
            const int written = snprintf(
                gD3SummaryBuf + pos, sizeof(gD3SummaryBuf) - pos,
                "%s%02x:%02x.%x(%04x:%04x)",
                pos > 0U ? " " : "",
                slot.bus, slot.slot, slot.func, vid, did);
            if (written > 0) {
                const size_t adv = static_cast<size_t>(written);
                pos = (pos + adv < sizeof(gD3SummaryBuf)) ? (pos + adv) : (sizeof(gD3SummaryBuf) - 1U);
            }
        }
    }
    iter->release();
}

static void lps0Enter(bool withTrace) {
    gLps0EnterOkMask = 0U;
    if (gCfg.noLps0 || gPepDev == nullptr) {
        return;
    }

    // Match Linux drivers/acpi/x86/s2idle.c dual-UUID sequence (AMD + MSFT)
    if ((gAmdMask & (1U << kAmdFnDisplayOff)) != 0U) {
        if (evalDsmFn(gPepDev, kUuidAmdLps0, gAmdRev, kAmdFnDisplayOff)) {
            gLps0EnterOkMask |= (1U << (16U + kAmdFnDisplayOff));
        }
    }
    if ((gMsftMask & (1U << kMsftFnDisplayOff)) != 0U) {
        if (evalDsmFn(gPepDev, kUuidMsftLps0, gMsftRev, kMsftFnDisplayOff)) {
            gLps0EnterOkMask |= (1U << kMsftFnDisplayOff);
        }
    }
    if (withTrace) {
        recordTrace(kTraceDsmDispOff);
    }

    if ((gAmdMask & (1U << kAmdFnEntry)) != 0U) {
        if (evalDsmFn(gPepDev, kUuidAmdLps0, gAmdRev, kAmdFnEntry)) {
            gLps0EnterOkMask |= (1U << (16U + kAmdFnEntry));
        }
    }
    if ((gMsftMask & (1U << kMsftFnMsEntry)) != 0U) {
        if (evalDsmFn(gPepDev, kUuidMsftLps0, gMsftRev, kMsftFnMsEntry)) {
            gLps0EnterOkMask |= (1U << kMsftFnMsEntry);
        }
    }
    if ((gMsftMask & (1U << kMsftFnEntry)) != 0U) {
        if (evalDsmFn(gPepDev, kUuidMsftLps0, gMsftRev, kMsftFnEntry)) {
            gLps0EnterOkMask |= (1U << kMsftFnEntry);
        }
    }
    if (withTrace) {
        recordTrace(kTraceDsmEntered);
    }
}

static void lps0Exit(bool withTrace) {
    gLps0ExitOkMask = 0U;
    if (gCfg.noLps0 || gPepDev == nullptr) {
        return;
    }

    // Keep the AMD exit before the Microsoft exit/display sequence, as in Linux s2idle.c.
    for (const Lps0DsmCall &call : kLps0ExitSequence) {
        const bool isAmd = (call.vendor == Lps0DsmVendor::Amd);
        const uint32_t functionMask = isAmd ? gAmdMask : gMsftMask;
        if ((functionMask & (1U << call.function)) == 0U) {
            continue;
        }
        const uint8_t *uuid = isAmd ? kUuidAmdLps0 : kUuidMsftLps0;
        const uint32_t revision = isAmd ? gAmdRev : gMsftRev;
        if (evalDsmFn(gPepDev, uuid, revision, call.function)) {
            const uint32_t successBit = isAmd ? 16U + call.function : call.function;
            gLps0ExitOkMask |= (1U << successBit);
        }
    }
    if (withTrace) {
        recordTrace(kTraceDsmExited);
    }
}

static void dictSetU64(OSDictionary *dict, const char *key, uint64_t val, unsigned int bits) {
    if (OSNumber *num = OSNumber::withNumber(static_cast<unsigned long long>(val), bits)) {
        dict->setObject(key, num);
        num->release();
    }
}

static void dictSetBool(OSDictionary *dict, const char *key, bool val) {
    dict->setObject(key, val ? kOSBooleanTrue : kOSBooleanFalse);
}

static void populateHwTelemetryDict(OSDictionary *dict) {
    if (OSString *verStr = OSString::withCString(xStringify(MODULE_VERSION))) {
        dict->setObject("Version", verStr);
        verStr->release();
    }
    dictSetBool(dict, "HwReady", (__atomic_load_n(&gHwReady, __ATOMIC_ACQUIRE) == 2));
    dictSetBool(dict, "PmRegistered", __atomic_load_n(&gPmRegistered, __ATOMIC_ACQUIRE));
    dictSetBool(dict, "PmHaltRouted", gPmHaltRouted);
    dictSetU64(dict, "LapicPmVec", gLapicPmVec, 8);
    dictSetBool(dict, "PmSendIpiReady", (gXnuPm.pmSendIPI != nullptr));
    dictSetU64(dict, "BspFallbackHalts", __atomic_load_n(&gBspFallbackHalts, __ATOMIC_ACQUIRE), 32);
    dictSetBool(dict, "AcpiRouted", gAcpiRouted);
    dictSetBool(dict, "PlatformActionsRegistered", gPlatformActionsRegistered);
    dictSetBool(dict, "FadtResolved", (gFadt != nullptr));
    const uint32_t fadtFlags = (gFadt != nullptr) ? gFadt->flags : 0U;
    dictSetU64(dict, "FadtFlags", fadtFlags, 32);
    dictSetBool(dict, "PmTmr32Bit", ((fadtFlags & kFadtFlagTmrValExt) != 0U));
    dictSetBool(dict, "LidFound", (gLidDev != nullptr));
    dictSetBool(dict, "WakeTypeSet", gWakeTypePublished);
    dictSetBool(dict, "IoapicMapped", (gIoapicVa != nullptr));
    dictSetBool(dict, "FchSscMapped", (gFchSscVa != nullptr));
    dictSetBool(dict, "HpetMapped", (gHpetVa != nullptr));
    dictSetU64(dict, "HpetFixes", gHpetFixCount, 32);
    dictSetBool(dict, "AmdGpioPresent", gAmdGpioPresent);
    dictSetBool(dict, "KbdBlFound", (gAtkdDev != nullptr));
    dictSetU64(dict, "KbdBlDstsRaw", gKbdBlDstsRaw, 32);
    dictSetBool(dict, "KbdBlTurnedOff", gKbdBlTurnedOff);
    dictSetU64(dict, "KbdBlSavedLevel", gSavedKbdBlLevel, 32);
    dictSetU64(dict, "GpioPin0Boot", gGpioPin0Boot, 32);
    dictSetU64(dict, "GpioPin54Boot", gGpioPin54Boot, 32);
    dictSetU64(dict, "IoapicMaxRedir", gIoapicMaxRedir, 32);
    dictSetU64(dict, "BspApicId", gBspApicId, 8);
    dictSetBool(dict, "ApC3Enabled", gCfg.apC3);
    dictSetBool(dict, "D3UnboundEnabled", gCfg.d3Unbound);
    dictSetBool(dict, "D3IgfxEnabled", gCfg.d3Igfx);
    dictSetBool(dict, "D3NvAudioEnabled", gCfg.d3NvidiaAudio);
    dictSetBool(dict, "NvGpuFound", gNvGpu.found);
    if (OSString *bdfStr = OSString::withCString(gNvGpuBdfBuf)) {
        dict->setObject("NvGpuBdf", bdfStr);
        bdfStr->release();
    }
    dictSetU64(dict, "NvGpuDid", gNvGpu.did, 16);
    if (OSString *nvModeStr = OSString::withCString(nvGpuPmModeName(gCfg.nvGpuPm))) {
        dict->setObject("NvGpuPmMode", nvModeStr);
        nvModeStr->release();
    }
    dictSetU64(dict, "NvGpuPmCap", gNvGpu.pmCap, 8);
    dictSetU64(dict, "NvGpuPcieCap", gNvGpu.pcieCap, 8);
    dictSetBool(dict, "NvGpuFlrCap", gNvGpu.flrSupported);
    dictSetU64(dict, "NvGpuPmcsrBoot", gNvGpu.pmcsrBoot, 16);
    dictSetBool(dict, "NvGpuNoSoftRst", (gNvGpu.pmcsrBoot & kPciPmcsrNoSoftRst) != 0U);
    dictSetBool(dict, "NvGpuAudioFound", gNvGpu.audioFound);
    dictSetBool(dict, "NvGpuRpFound", gNvGpu.rpFound);
    dictSetBool(dict, "NvGpuRpIsGpp0", gNvGpu.rpIsPhoenixGpp0);
    dictSetU64(dict, "NvGpuPerstGpioBoot", gNvGpu.perstGpioBoot, 32);
    dictSetU64(dict, "NvGpuPwokGpioBoot", gNvGpu.pwokGpioBoot, 32);
    dictSetBool(dict, "UserInputEnabled", gCfg.userInput);
    dictSetU64(dict, "UserInputCalls", gUserInputCalls, 32);
    dictSetBool(dict, "KbdBlEnabled", gCfg.kbdBl);
    dictSetBool(dict, "EcDrainEnabled", gCfg.ecDrain);
    dictSetBool(dict, "Pc6Enabled", gCfg.pc6);
    dictSetBool(dict, "HpetFixEnabled", gCfg.hpetFix);
    dictSetU64(dict, "TestMs", gCfg.testMs, 32);
    const char *modeStr = (gCfg.mode == IdleMode::Mwait) ? "mwait"
                        : (gCfg.mode == IdleMode::C2) ? "c2" : "c3";
    if (OSString *mStr = OSString::withCString(modeStr)) {
        dict->setObject("IdleMode", mStr);
        mStr->release();
    }
    dictSetU64(dict, "CpuHaltStateOff", gCpuHaltStateOff, 32);
    dictSetU64(dict, "ApHalts", __atomic_load_n(&gApHalts, __ATOMIC_ACQUIRE), 32);
    dictSetU64(dict, "ApWakes", __atomic_load_n(&gApWakes, __ATOMIC_ACQUIRE), 32);
    dictSetBool(dict, "PmcMapped", (gPmcVa != nullptr));
    dictSetBool(dict, "MetricsMapped", (gSmuMetricsVa != nullptr));
    dictSetU64(dict, "SmuVersion", gSmuVersion, 32);
    dictSetU64(dict, "ActiveConstraints", gActiveConstraints, 32);
    dictSetBool(dict, "PepFound", (gPepDev != nullptr));
    const char *pepName = (gPepDev != nullptr && gPepDev->getName() != nullptr) ? gPepDev->getName() : "none";
    if (OSString *pepStr = OSString::withCString(pepName)) {
        dict->setObject("PepName", pepStr);
        pepStr->release();
    }
    dictSetU64(dict, "MsftMask", gMsftMask, 32);
    dictSetU64(dict, "MsftRev", gMsftRev, 32);
    dictSetU64(dict, "AmdMask", gAmdMask, 32);
    dictSetU64(dict, "AmdRev", gAmdRev, 32);
    dictSetU64(dict, "CStateBase", gCStateBase, 16);
    dictSetBool(dict, "MwaitIbe", gMwaitIbe);
    dictSetBool(dict, "MwaitxAvail", gMwaitxAvail);
    dictSetU64(dict, "TscFreqHz", gTscFreqHz, 64);
    dictSetBool(dict, "X2Apic", gX2apic);
    dictSetBool(dict, "GpioWake", gCfg.gpioWake);
    dictSetBool(dict, "RtcWake", gCfg.rtcWake);
    dictSetBool(dict, "StrictWake", gCfg.strictWake);
    dictSetBool(dict, "TmrWake", gCfg.tmrWake);
    dictSetU64(dict, "SleepCount", gSleepCount, 32);
    if (gFreeSlotsScanned) {
        dictSetU64(dict, "TraceFreeCount", gFreeTraceCount, 32);
        if (OSString *freeStr = OSString::withCString(gFreeTraceBuf)) {
            dict->setObject("TraceFreeSlots", freeStr);
            freeStr->release();
        }
    }
    if (gCfg.traceIndex != 0U) {
        dictSetU64(dict, "TraceByte", gCfg.traceIndex, 8);
        dictSetU64(dict, "PrevTraceByte", gPrevTraceByte, 8);
        if (OSString *prevStr = OSString::withCString(traceStageName(gPrevTraceByte))) {
            dict->setObject("PrevTraceStage", prevStr);
            prevStr->release();
        }
        const char *stStr = gTraceActive ? "active" : (gTraceRefused ? "refused" : "inactive");
        if (OSString *tsStr = OSString::withCString(stStr)) {
            dict->setObject("TraceStatus", tsStr);
            tsStr->release();
        }
    }
}

static bool publishBootTelemetry() {
    IOPMrootDomain *rootDomain = IOService::getPMRootDomain();
    if (rootDomain == nullptr) {
        return false;
    }
    OSDictionary *dict = OSDictionary::withCapacity(96);
    if (dict == nullptr) {
        return false;
    }
    populateHwTelemetryDict(dict);
    if (gPmcVa != nullptr) {
        dictSetU64(dict, "BootIdlemask", pmcRead32(gIdlemaskReg), 32);
    }
    rootDomain->setProperty("AMDS0ixTelemetry", dict);
    dict->release();
    return true;
}

static void publishSleepTelemetry() {
    if (!gLastSummary.valid) {
        return;
    }

    gSleepCount++;

    char blockerBuf[512];
    blockerBuf[0] = '\0';
    uint32_t blockerCount = 0;

    if (gHasLastMetrics) {
        blockerCount = formatSmuBlockers(gLastMetrics, gActiveConstraints, blockerBuf, sizeof(blockerBuf));
    }

    const bool pmTmr32 = (gFadt != nullptr && ((gFadt->flags & kFadtFlagTmrValExt) != 0U));
    SYSLOG("amds0ix",
           "wake1: s0i3=%u s0i3Us=%llu fchUs=%llu idle=(0x%08x->0x%08x) iters=%u spin=%d test=%d mwx=%d tmr32=%d",
           gHasLastMetrics ? gLastMetrics.s0i3LastEntryStatus : 0U,
           gHasLastMetrics ? static_cast<unsigned long long>(gLastMetrics.timeInS0i3LastUs) : 0ULL,
           static_cast<unsigned long long>(gLastSummary.fchS0i3ResidencyUs),
           gLastSummary.idlemaskBefore,
           gLastSummary.idlemaskAfter,
           gLastSummary.iters,
           gLastSummary.spinAbort ? 1 : 0,
           gLastSummary.testWake ? 1 : 0,
           gLastSummary.mwaitxUsed ? 1 : 0,
           pmTmr32 ? 1 : 0);
    SYSLOG("amds0ix",
           "wake2: pm1=0x%04x gpe=0x%08x gpio=0x%08x irr=0x%08x tmr=%d apC3=%u apH=%u apW=%u d3=%u",
           gLastSummary.wake.pm1Wake,
           gLastSummary.wake.gpeWake,
           gLastSummary.wake.gpioWake,
           gLastSummary.wake.irrWake,
           gLastSummary.wake.tmrWake ? 1 : 0,
           gLastSummary.apC3Parked,
           __atomic_load_n(&gApHalts, __ATOMIC_ACQUIRE),
           __atomic_load_n(&gApWakes, __ATOMIC_ACQUIRE),
           gLastSummary.d3UnboundCount);
    SYSLOG("amds0ix",
           "wake3: dsm=(pa=%d,en=0x%x,ex=0x%x) ec=(0x%02x,%u,0x%02x) ui=%u wt=%d lid=%d blk(%u)=[%s]",
           gLastSummary.lps0ViaPlatformAction ? 1 : 0,
           gLastSummary.lps0EnterOkMask,
           gLastSummary.lps0ExitOkMask,
           gLastSummary.ecStsBefore,
           gLastSummary.ecDrainedCount,
           gLastSummary.ecLastQuery,
           gUserInputCalls,
           gLastSummary.wakeTypePublished ? 1 : 0,
           gLastSummary.lidOpenOnWake ? 1 : 0,
           blockerCount,
           blockerBuf[0] != '\0' ? blockerBuf : "none");
    SYSLOG("amds0ix",
           "wake4: sci=(0x%x->0x%x) g7=(0x%x->0x%x) p0=(0x%x->0x%x) p54=(0x%x->0x%x)",
           gLastSummary.sciRteBefore,
           gLastSummary.sciRteDuring,
           gLastSummary.gpioRteBefore,
           gLastSummary.gpioRteDuring,
           gLastSummary.gpioPin0Before,
           gLastSummary.gpioPin0During,
           gLastSummary.gpioPin54Before,
           gLastSummary.gpioPin54During);
    SYSLOG("amds0ix",
           "wake5: nvgpu=%d mode=%s pmcsr=(0x%04x->0x%04x->0x%04x) cmd=0x%04x vid=0x%04x flr=(%d,%ums) perst=(%d,%ums) dxio=(%d,%d) lc=(0x%02x->0x%02x->0x%02x)",
           gNvGpu.found ? 1 : 0,
           nvGpuPmModeName(gCfg.nvGpuPm),
           gLastSummary.nvGpuPmcsrBefore,
           gLastSummary.nvGpuPmcsrSleep,
           gLastSummary.nvGpuPmcsrWake,
           gLastSummary.nvGpuCmdWake,
           gLastSummary.nvGpuVendorWake,
           gLastSummary.nvGpuFlrDone ? 1 : 0,
           gLastSummary.nvGpuFlrWaitMs,
           gLastSummary.nvGpuPerstDone ? 1 : 0,
           gLastSummary.nvGpuPerstWaitMs,
           gLastSummary.nvGpuDxioDownOk ? 1 : 0,
           gLastSummary.nvGpuDxioUpOk ? 1 : 0,
           gLastSummary.nvGpuLcBefore,
           gLastSummary.nvGpuLcSleep,
           gLastSummary.nvGpuLcWake);

    if (gHasLastMetrics && gLastMetrics.s0i3LastEntryStatus == 0U) {
        SYSLOG("amds0ix",
               "WARNING: Hardware S0i3 NOT reached (idle=0x%08x blk=[%s]) - do not bag!",
               gLastSummary.idlemaskBefore,
               blockerBuf[0] != '\0' ? blockerBuf : "none");
    }

    IOPMrootDomain *rootDomain = IOService::getPMRootDomain();
    if (rootDomain == nullptr) {
        return;
    }

    OSDictionary *dict = OSDictionary::withCapacity(128);
    if (dict == nullptr) {
        return;
    }

    populateHwTelemetryDict(dict);

    if (gHasLastMetrics) {
        dictSetBool(dict, "S0i3LastStatus", (gLastMetrics.s0i3LastEntryStatus != 0U));
        dictSetU64(dict, "S0i3TableVersion", gLastMetrics.tableVersion, 32);
        dictSetU64(dict, "S0i3HintCount", gLastMetrics.hintCount, 32);
        dictSetU64(dict, "S0i3LastTimeUs", gLastMetrics.timeInS0i3LastUs, 64);
        dictSetU64(dict, "S0i3TotalTimeUs", gLastMetrics.timeInS0i3TotalUs, 64);
        dictSetU64(dict, "S0i3EnterTimeUs", gLastMetrics.timeEnteringS0i3LastUs, 64);
        dictSetU64(dict, "S0i3ResumeTimeUs", gLastMetrics.timeToResumeLastUs, 64);
    }

    dictSetU64(dict, "FchS0i3ResidencyUs", gLastSummary.fchS0i3ResidencyUs, 64);
    dictSetBool(dict, "Lps0ViaPlatformAction", gLastSummary.lps0ViaPlatformAction);
    dictSetU64(dict, "ApC3Parked", gLastSummary.apC3Parked, 32);
    dictSetU64(dict, "D3UnboundCount", gLastSummary.d3UnboundCount, 32);
    if (OSString *d3Str = OSString::withCString(gD3SummaryBuf)) {
        dict->setObject("D3UnboundDevs", d3Str);
        d3Str->release();
    }
    dictSetU64(dict, "Pm1EnDuring", gLastSummary.pm1EnDuring, 16);
    dictSetU64(dict, "Gpe0EnDuring", gLastSummary.gpe0EnDuring, 32);
    dictSetU64(dict, "Lps0EnterOkMask", gLastSummary.lps0EnterOkMask, 32);
    dictSetU64(dict, "Lps0ExitOkMask", gLastSummary.lps0ExitOkMask, 32);
    dictSetU64(dict, "SciRteBefore", gLastSummary.sciRteBefore, 32);
    dictSetU64(dict, "SciRteDuring", gLastSummary.sciRteDuring, 32);
    dictSetU64(dict, "GpioRteBefore", gLastSummary.gpioRteBefore, 32);
    dictSetU64(dict, "GpioRteDuring", gLastSummary.gpioRteDuring, 32);
    dictSetU64(dict, "GpioPin0Before", gLastSummary.gpioPin0Before, 32);
    dictSetU64(dict, "GpioPin0During", gLastSummary.gpioPin0During, 32);
    dictSetU64(dict, "GpioPin54Before", gLastSummary.gpioPin54Before, 32);
    dictSetU64(dict, "GpioPin54During", gLastSummary.gpioPin54During, 32);
    dictSetU64(dict, "GpioWakeSts0Before", gLastSummary.gpioWakeSts0Before, 32);
    dictSetU64(dict, "GpioWakeSts1Before", gLastSummary.gpioWakeSts1Before, 32);
    dictSetU64(dict, "GpioWakeSts0During", gLastSummary.gpioWakeSts0During, 32);
    dictSetU64(dict, "GpioWakeSts1During", gLastSummary.gpioWakeSts1During, 32);
    dictSetU64(dict, "EcStsBefore", gLastSummary.ecStsBefore, 8);
    dictSetU64(dict, "EcDrainedCount", gLastSummary.ecDrainedCount, 32);
    dictSetU64(dict, "EcLastQuery", gLastSummary.ecLastQuery, 8);
    dictSetU64(dict, "IdlemaskBefore", gLastSummary.idlemaskBefore, 32);
    dictSetU64(dict, "IdlemaskAfter", gLastSummary.idlemaskAfter, 32);
    dictSetU64(dict, "LastWakePm1", gLastSummary.wake.pm1Wake, 16);
    dictSetU64(dict, "LastWakeGpe", gLastSummary.wake.gpeWake, 32);
    dictSetU64(dict, "LastWakeGpio", gLastSummary.wake.gpioWake, 32);
    dictSetU64(dict, "LastWakeIrr", gLastSummary.wake.irrWake, 32);
    dictSetBool(dict, "LastWakeTmr", gLastSummary.wake.tmrWake);
    dictSetBool(dict, "LastTestWake", gLastSummary.testWake);
    dictSetBool(dict, "MwaitxUsed", gLastSummary.mwaitxUsed);
    dictSetBool(dict, "LastWakeTypePublished", gLastSummary.wakeTypePublished);
    dictSetBool(dict, "LidOpenOnWake", gLastSummary.lidOpenOnWake);
    dictSetU64(dict, "LastSleepIters", gLastSummary.iters, 32);
    dictSetU64(dict, "LastPmTmrTicks", gLastSummary.pmTmrTicks, 32);
    dictSetBool(dict, "LastSpinAbort", gLastSummary.spinAbort);
    dictSetU64(dict, "NvGpuPmcsrBefore", gLastSummary.nvGpuPmcsrBefore, 16);
    dictSetU64(dict, "NvGpuPmcsrSleep", gLastSummary.nvGpuPmcsrSleep, 16);
    dictSetU64(dict, "NvGpuPmcsrWake", gLastSummary.nvGpuPmcsrWake, 16);
    dictSetU64(dict, "NvGpuCmdWake", gLastSummary.nvGpuCmdWake, 16);
    dictSetU64(dict, "NvGpuVendorWake", gLastSummary.nvGpuVendorWake, 16);
    dictSetBool(dict, "NvGpuFlrDone", gLastSummary.nvGpuFlrDone);
    dictSetU64(dict, "NvGpuFlrWaitMs", gLastSummary.nvGpuFlrWaitMs, 32);
    dictSetBool(dict, "NvGpuPerstDone", gLastSummary.nvGpuPerstDone);
    dictSetU64(dict, "NvGpuPerstWaitMs", gLastSummary.nvGpuPerstWaitMs, 32);
    dictSetBool(dict, "NvGpuDxioDownOk", gLastSummary.nvGpuDxioDownOk);
    dictSetBool(dict, "NvGpuDxioUpOk", gLastSummary.nvGpuDxioUpOk);
    dictSetU64(dict, "NvGpuLcBefore", gLastSummary.nvGpuLcBefore, 8);
    dictSetU64(dict, "NvGpuLcSleep", gLastSummary.nvGpuLcSleep, 8);
    dictSetU64(dict, "NvGpuLcWake", gLastSummary.nvGpuLcWake, 8);

    if (OSString *blkStr = OSString::withCString(blockerBuf)) {
        dict->setObject("LastBlockers", blkStr);
        blkStr->release();
    }

    rootDomain->setProperty("AMDS0ixTelemetry", dict);
    dict->release();
    recordTrace(kTracePublished);
}

static void promoteFullWakeIfNeeded() {
    if (!gLastSummary.valid || gWakeTypePublished || !gLastLidOpen ||
        !shouldPromoteFullWake(gLastSummary.wake, gLastSummary.testWake,
                               gCfg.strictWake, gCfg.userInput)) {
        return;
    }
    if (gFnReportUserInput != nullptr) {
        if (IOPMrootDomain *rd = IOService::getPMRootDomain()) {
            gUserInputCalls++;
            gFnReportUserInput(rd);
        }
    }
}

static void publishWakeTypeUserIfNeeded() {
    gWakeTypePublished = false;
    const bool lidOpen = evalLidOpen();
    gLastLidOpen = lidOpen;
    gLastSummary.lidOpenOnWake = lidOpen;
    gLastSummary.wakeTypePublished = false;

    if (!gLastSummary.valid) {
        return;
    }
    IOPMrootDomain *rootDomain = IOService::getPMRootDomain();
    if (rootDomain == nullptr) {
        return;
    }
    uint32_t sleepType = 0U;
    if (OSNumber *stNum = OSDynamicCast(OSNumber, rootDomain->getProperty("IOPMSystemSleepType"))) {
        sleepType = stNum->unsigned32BitValue();
    }
    bool wakeTypeAlreadySet = false;
    if (OSString *wtStr = OSDynamicCast(OSString, rootDomain->getProperty("Wake Type"))) {
        wakeTypeAlreadySet = (wtStr->getLength() > 0U);
    }
    if (shouldPublishWakeTypeUser(sleepType, wakeTypeAlreadySet, lidOpen,
                                  gLastSummary.wake, gLastSummary.testWake,
                                  gCfg.strictWake, gCfg.userInput)) {
        if (OSString *userStr = OSString::withCString("User")) {
            rootDomain->setProperty("Wake Type", userStr);
            userStr->release();
            gWakeTypePublished = true;
            gLastSummary.wakeTypePublished = true;
        }
    }
}

static void deferredPublishCallback(thread_call_param_t, thread_call_param_t) {
    if (gLastSummary.valid) {
        const uint32_t gpioW = gLastSummary.wake.gpioWake;
        if ((gpioW & kGpioWakeSrcPin0) != 0U) {
            evalGpioEvt(0U);
        }
        if ((gpioW & kGpioWakeSrcPin54) != 0U) {
            evalGpioEvt(kAmdGpioPin54Idx);
        }
    }
    promoteFullWakeIfNeeded();
}

static void deferredFullWakeCallback(thread_call_param_t, thread_call_param_t) {
    promoteFullWakeIfNeeded();
}

static void scheduleTelemetryPublish() {
    if (gPublishCall != nullptr) {
        uint64_t deadline = 0;
        clock_interval_to_deadline(100, kMillisecondScale, &deadline);
        thread_call_enter_delayed(gPublishCall, deadline);
    }
    if (gFullWakeCall != nullptr &&
        !gWakeTypePublished &&
        gLastLidOpen &&
        gLastSummary.valid &&
        shouldPromoteFullWake(gLastSummary.wake, gLastSummary.testWake,
                              gCfg.strictWake, gCfg.userInput)) {
        uint64_t deadline = 0;
        clock_interval_to_deadline(2000, kMillisecondScale, &deadline);
        thread_call_enter_delayed(gFullWakeCall, deadline);
    }
}

// -----------------------------------------------------------------------------
// IF=0 Safe Helpers inside _pmCPUHalt(3) (zero allocations, zero locks)
// -----------------------------------------------------------------------------

static void zeroSmuMetricsBuffer() {
    if (gSmuMetricsVa == nullptr) {
        return;
    }
    volatile uint32_t *dw = reinterpret_cast<volatile uint32_t *>(gSmuMetricsVa);
    constexpr uint32_t kDwords = kSmuMetricsSize / 4U;
    for (uint32_t i = 0; i < kDwords; ++i) {
        dw[i] = 0U;
    }
}

static void copySmuMetricsFromDram(SmuMetricsTable *dst) {
    if (gSmuMetricsVa == nullptr || dst == nullptr) {
        return;
    }
    const volatile uint32_t *srcDw = reinterpret_cast<const volatile uint32_t *>(gSmuMetricsVa);
    uint32_t *dstDw = reinterpret_cast<uint32_t *>(dst);
    constexpr uint32_t kDwords = kSmuMetricsSize / 4U;
    for (uint32_t i = 0; i < kDwords; ++i) {
        dstDw[i] = srcDw[i];
    }
}

static uint32_t readLapicIrrWord(uint32_t idx) {
    if (gX2apic) {
        return static_cast<uint32_t>(rdmsr64(kMsrX2ApicIrrBase + idx));
    }
    if (gLapicVa != nullptr) {
        return *reinterpret_cast<volatile uint32_t *>(gLapicVa + kLapicIrrBase + (idx * 0x10U));
    }
    return 0;
}

static void readIrrSnapshot(uint32_t out[7]) {
    for (uint32_t i = 0; i < 7; ++i) {
        out[i] = readLapicIrrWord(i + 1U);
    }
}

static uint32_t readGpePending(uint16_t gpe0Base, uint8_t gpe0Len) {
    if (gpe0Base == 0 || gpe0Len < 2) {
        return 0;
    }
    const uint8_t half = gpe0Len / 2U;
    uint32_t pending = 0;
    for (uint8_t i = 0; i < half && i < 4; ++i) {
        const uint8_t sts = ioIn8(static_cast<uint16_t>(gpe0Base + i));
        const uint8_t en  = ioIn8(static_cast<uint16_t>(gpe0Base + half + i));
        pending |= static_cast<uint32_t>(sts & en) << (8U * i);
    }
    return pending;
}

static uint32_t ioapicRead32(uint32_t reg) {
    *reinterpret_cast<volatile uint32_t *>(gIoapicVa) = reg;
    (void)*reinterpret_cast<volatile uint32_t *>(gIoapicVa);
    return *reinterpret_cast<volatile uint32_t *>(gIoapicVa + 0x10U);
}

static void ioapicWrite32(uint32_t reg, uint32_t val) {
    *reinterpret_cast<volatile uint32_t *>(gIoapicVa) = reg;
    *reinterpret_cast<volatile uint32_t *>(gIoapicVa + 0x10U) = val;
}

static void ioapicReadRte(uint32_t irq, uint32_t *lo, uint32_t *hi) {
    *lo = ioapicRead32(kIoapicRedTblBase + (2U * irq));
    *hi = ioapicRead32(kIoapicRedTblBase + (2U * irq) + 1U);
}

static void ioapicWriteRteUnmasked(uint32_t irq, uint32_t newLo, uint32_t newHi) {
    ioapicWrite32(kIoapicRedTblBase + (2U * irq) + 1U, newHi);
    ioapicWrite32(kIoapicRedTblBase + (2U * irq), newLo);
}

static void ioapicRestoreRte(uint32_t irq, uint32_t origLo, uint32_t origHi) {
    ioapicWrite32(kIoapicRedTblBase + (2U * irq), origLo | kIoapicRteMaskBit);
    ioapicWrite32(kIoapicRedTblBase + (2U * irq) + 1U, origHi);
    ioapicWrite32(kIoapicRedTblBase + (2U * irq), origLo);
}

static void clearAllGpe0Status(uint16_t gpe0Base, uint8_t gpe0Len) {
    if (gpe0Base == 0 || gpe0Len < 2) {
        return;
    }
    const uint8_t half = gpe0Len / 2U;
    for (uint8_t i = 0; i < half && i < 8; ++i) {
        const uint8_t sts = ioIn8(static_cast<uint16_t>(gpe0Base + i));
        if (sts != 0) {
            ioOut8(static_cast<uint16_t>(gpe0Base + i), sts); // Write-1-to-clear
        }
    }
}

static uint32_t readGpeEnables(uint16_t gpe0Base, uint8_t gpe0Len) {
    if (gpe0Base == 0 || gpe0Len < 2) {
        return 0;
    }
    const uint8_t half = gpe0Len / 2U;
    uint32_t enMask = 0;
    for (uint8_t i = 0; i < half && i < 4; ++i) {
        enMask |= static_cast<uint32_t>(ioIn8(static_cast<uint16_t>(gpe0Base + half + i))) << (8U * i);
    }
    return enMask;
}

static inline uint32_t fchRead32(uint32_t off) {
    return *reinterpret_cast<volatile uint32_t *>(gFchSscVa + off);
}

static inline void fchWrite32(uint32_t off, uint32_t val) {
    *reinterpret_cast<volatile uint32_t *>(gFchSscVa + off) = val;
}

static uint64_t readFchS0i3ResidencyUs() {
    if (gFchSscVa == nullptr) {
        return 0ULL;
    }
    const uint32_t entryLo = fchRead32(kFchS0i3EntryTimeLo);
    const uint32_t entryHi = fchRead32(kFchS0i3EntryTimeHi);
    const uint32_t exitLo  = fchRead32(kFchS0i3ExitTimeLo);
    const uint32_t exitHi  = fchRead32(kFchS0i3ExitTimeHi);
    return computeFchS0i3ResidencyUs(entryLo, entryHi, exitLo, exitHi);
}

static uint8_t readCurrentApicId() {
    if (gX2apic) {
        return static_cast<uint8_t>(rdmsr64(0x802U) & 0xFFU);
    }
    if (gLapicVa != nullptr) {
        return static_cast<uint8_t>((*reinterpret_cast<volatile uint32_t *>(gLapicVa + 0x20U) >> 24) & 0xFFU);
    }
    return 0U;
}

// -----------------------------------------------------------------------------
// Hook Implementations
// -----------------------------------------------------------------------------

static inline void ensurePc6Enabled() {
    if (gCfg.pc6) {
        const uint64_t val = rdmsr64(kMsrAmdPc6En);
        if ((val & kAmdPc6EnBit) == 0ULL) {
            wrmsr64(kMsrAmdPc6En, val | kAmdPc6EnBit);
        }
    }
}

static inline void sendDirectLapicIpi(uint32_t apicId, uint8_t vec) {
    if (gX2apic) {
        __asm__ volatile("mfence" ::: "memory");
        wrmsr64(0x830U, (static_cast<uint64_t>(apicId) << 32) | static_cast<uint32_t>(vec));
        return;
    }
    if (gLapicVa != nullptr) {
        volatile uint32_t *lapic = reinterpret_cast<volatile uint32_t *>(gLapicVa);
        for (int i = 0; i < 10000 && (lapic[0x300U / 4U] & 0x1000U) != 0U; ++i) {
            __asm__ volatile("pause");
        }
        lapic[0x310U / 4U] = apicId << 24;
        lapic[0x300U / 4U] = 0x00004000U | static_cast<uint32_t>(vec); // Fixed, Edge, Assert
    }
}

static void drainPendingEcSci(uint8_t *stsOut, uint32_t *drainedOut, uint8_t *lastQueryOut) {
    const uint8_t ecSts = ioIn8(kEcCmdPort);
    if (stsOut != nullptr) {
        *stsOut = ecSts;
    }
    uint32_t drained = 0U;
    uint8_t lastQ = 0U;
    if (gCfg.ecDrain && ecSts != 0xFFU && (ecSts & kEcSciEvtBit) != 0U) {
        for (uint32_t i = 0U; i < 8U && (ioIn8(kEcCmdPort) & kEcSciEvtBit) != 0U; ++i) {
            uint32_t t = 0U;
            for (; t < 500U && (ioIn8(kEcCmdPort) & kEcIbfBit) != 0U; ++t) {
                __asm__ volatile("pause");
            }
            if (t >= 500U) {
                break;
            }
            ioOut8(kEcCmdPort, kEcQueryCmd);
            t = 0U;
            for (; t < 500U && (ioIn8(kEcCmdPort) & kEcObfBit) == 0U; ++t) {
                __asm__ volatile("pause");
            }
            if (t >= 500U) {
                break;
            }
            lastQ = ioIn8(kEcDataPort);
            drained++;
        }
    }
    if (drainedOut != nullptr) {
        *drainedOut = drained;
    }
    if (lastQueryOut != nullptr) {
        *lastQueryOut = lastQ;
    }
}

static void runBspS0ixHalt(bool viaPmDispatch) {
    recordTrace(kTraceHaltEnter);
    const uint8_t bspApicId = readCurrentApicId();
    gBspApicId = bspApicId;

    uint16_t pm1Evt = 0;
    uint16_t pm1Len = 0;
    uint16_t pmTmr  = kDefaultPmTmrPort;
    uint16_t gpe0   = 0;
    uint8_t  gpeLen = 0;

    if (gFadt != nullptr) {
        if (gFadt->pm1aEventBlock != 0 && gFadt->pm1aEventBlock < 0x10000U) {
            pm1Evt = static_cast<uint16_t>(gFadt->pm1aEventBlock);
            pm1Len = gFadt->pm1EventLength;
        }
        if (gFadt->pmTimerBlock != 0 && gFadt->pmTimerBlock < 0x10000U) {
            pmTmr = static_cast<uint16_t>(gFadt->pmTimerBlock);
        }
        if (gFadt->gpe0Block != 0 && gFadt->gpe0Block < 0x10000U) {
            gpe0   = static_cast<uint16_t>(gFadt->gpe0Block);
            gpeLen = gFadt->gpe0BlockLength;
        }
    }

    const uint16_t pm1EnPort = (pm1Evt != 0 && pm1Len >= 4) ? static_cast<uint16_t>(pm1Evt + (pm1Len / 2U)) : 0;
    uint16_t savedPm1En = 0;
    if (pm1Evt != 0) {
        ioOut16(pm1Evt, kPm1ClearMask);
        if (pm1EnPort != 0) {
            savedPm1En = ioIn16(pm1EnPort);
            uint16_t newPm1En = static_cast<uint16_t>(savedPm1En | kPm1PwrBtnSts);
            if (!gCfg.rtcWake) {
                newPm1En = static_cast<uint16_t>(newPm1En & ~kPm1RtcEn);
            }
            if (gCfg.tmrWake) {
                newPm1En = static_cast<uint16_t>(newPm1En | kPm1TmrEn);
            } else {
                newPm1En = static_cast<uint16_t>(newPm1En & ~kPm1TmrEn);
            }
            ioOut16(pm1EnPort, newPm1En);
        }
    }

    uint8_t  ecStsBefore    = 0;
    uint32_t ecDrainedCount = 0;
    uint8_t  ecLastQuery    = 0;
    drainPendingEcSci(&ecStsBefore, &ecDrainedCount, &ecLastQuery);

    if (gCfg.ecWake && gpe0 != 0 && gpeLen >= 2) {
        const uint16_t gpe0EnPort = static_cast<uint16_t>(gpe0 + (gpeLen / 2U));
        const uint8_t curGpeEn0 = ioIn8(gpe0EnPort);
        // Arm GPE 0x4 (EC0_ / LID0 wake) and clear residual EC status from lps0Enter()
        ioOut8(gpe0EnPort, static_cast<uint8_t>(curGpeEn0 | (1U << 4)));
        clearAllGpe0Status(gpe0, gpeLen);
    }

    // Ensure SCI and AMD GPIO (IRQ 7) I/O APIC redirection entries are unmasked
    // and routed to BSP so wake events reach CPU0 from C3/MWAIT.
    uint32_t sciIrq = 9U;
    uint32_t sciOrigLo = 0, sciOrigHi = 0, sciDuringLo = 0;
    uint32_t gpioOrigLo = 0, gpioOrigHi = 0, gpioDuringLo = 0;
    bool sciSaved = false;
    bool gpioSaved = false;

    if (gIoapicVa != nullptr) {
        const uint32_t maxRedir = (ioapicRead32(kIoapicRegVer) >> 16) & 0xFFU;
        gIoapicMaxRedir = maxRedir;
        if (maxRedir >= 15U && maxRedir <= 63U) {
            if (gFadt != nullptr && gFadt->sciInterrupt != 0U && gFadt->sciInterrupt <= maxRedir) {
                sciIrq = gFadt->sciInterrupt;
            }
            if (sciIrq <= maxRedir) {
                ioapicReadRte(sciIrq, &sciOrigLo, &sciOrigHi);
                const IoapicRteUpdate sciUpd = computeWakeIoapicRte(sciOrigLo, sciOrigHi, bspApicId);
                if (sciUpd.valid) {
                    sciDuringLo = sciUpd.newLo;
                    if (sciUpd.newLo != sciOrigLo || sciUpd.newHi != sciOrigHi) {
                        ioapicWriteRteUnmasked(sciIrq, sciUpd.newLo, sciUpd.newHi);
                        sciSaved = true;
                    }
                } else {
                    sciDuringLo = sciOrigLo;
                }
            }
            if (gCfg.gpioWake && sciIrq != kAmdGpioIrq && kAmdGpioIrq <= maxRedir) {
                ioapicReadRte(kAmdGpioIrq, &gpioOrigLo, &gpioOrigHi);
                const IoapicRteUpdate gpioUpd = computeWakeIoapicRte(gpioOrigLo, gpioOrigHi, bspApicId, true);
                if (gpioUpd.valid) {
                    gpioDuringLo = gpioUpd.newLo;
                    if (gpioUpd.newLo != gpioOrigLo || gpioUpd.newHi != gpioOrigHi) {
                        ioapicWriteRteUnmasked(kAmdGpioIrq, gpioUpd.newLo, gpioUpd.newHi);
                        gpioSaved = true;
                    }
                } else {
                    gpioDuringLo = gpioOrigLo;
                }
            }
        }
    }

    uint32_t gpioPin0Orig = 0, gpioPin0During = 0;
    uint32_t gpioPin54Orig = 0, gpioPin54During = 0;
    uint32_t gpioWakeSts0Before = 0, gpioWakeSts1Before = 0;
    uint32_t gpioWakeSts0During = 0, gpioWakeSts1During = 0;
    AmdGpioPinUpdate pin0Upd {};
    AmdGpioPinUpdate pin54Upd {};
    bool gpioPin0Saved = false;
    bool gpioPin54Saved = false;
    if (gCfg.gpioWake && gAmdGpioPresent && gFchSscVa != nullptr) {
        gpioWakeSts0Before = fchRead32(kAmdGpioWakeSts0Off);
        gpioWakeSts1Before = fchRead32(kAmdGpioWakeSts1Off);
        gpioPin0Orig = fchRead32(kAmdGpioPin0Off);
        pin0Upd = computeAmdGpioPinWake(gpioPin0Orig, selectAmdGpioPin0Trigger(gpioPin0Orig));
        if (pin0Upd.valid) {
            fchWrite32(kAmdGpioPin0Off, pin0Upd.armVal);
            gpioPin0During = fchRead32(kAmdGpioPin0Off);
            gpioPin0Saved = true;
        }
        gpioPin54Orig = fchRead32(kAmdGpioPin54Off);
        pin54Upd = computeAmdGpioPinWake(gpioPin54Orig, kAmdGpioTrigEdgeLow);
        if (pin54Upd.valid) {
            fchWrite32(kAmdGpioPin54Off, pin54Upd.armVal);
            gpioPin54During = fchRead32(kAmdGpioPin54Off);
            gpioPin54Saved = true;
        }
        if (gpioPin0Saved || gpioPin54Saved) {
            // Pulse EOI_MASK before sleep so any stale latched IRQ 7 from boot/VoodooGPIOAMD clears
            fchWrite32(kAmdGpioMasterOff, fchRead32(kAmdGpioMasterOff) | kAmdGpioMasterEoiBit);
            (void)fchRead32(kAmdGpioMasterOff);
        }
    }

    uint32_t irrSnap[7] {};
    readIrrSnapshot(irrSnap);

    // Snapshot SMU idlemask and reset SMU S0i3 logging counters before entering sleep
    const uint32_t idlemaskBefore = (gPmcVa != nullptr) ? pmcRead32(gIdlemaskReg) : 0U;
    if (gSmuMetricsVa != nullptr && !gCfg.noMetrics) {
        zeroSmuMetricsBuffer();
        (void)pmcSendCmd(kSmuMsgLogReset, 0U);
        (void)pmcSendCmd(kSmuMsgLogStart, 0U);
    }
    recordTrace(kTraceSmuLogStart);

    const uint32_t enterResp = pmcSendCmd(kSmuMsgOsHint, 1U);
    recordTrace(kTraceSmuHintOn);

    const uint16_t pm1EnDuring  = (pm1EnPort != 0) ? ioIn16(pm1EnPort) : 0U;
    const uint32_t gpe0EnDuring = readGpeEnables(gpe0, gpeLen);

    WakeStatus wake {};
    bool testWake = false;
    bool mwaitxUsed = false;
    const uint32_t mwaitxSliceEbx = computeMwaitxSliceEbx(gTscFreqHz, kMwaitxSliceMs);
    uint32_t iters = 0;
    uint64_t elapsedTicks = 0ULL;
    IdleEscalationState esc(gCfg.mode, gMwaitIbe);
    const uint32_t sleepStartTmr = ioIn32(pmTmr) & kPmTmrMask24;

    while (true) {
        const uint16_t curPm1 = (pm1Evt != 0) ? ioIn16(pm1Evt) : 0;
        const uint32_t curGpe = readGpePending(gpe0, gpeLen);
        const uint32_t curGpioWake = (gCfg.gpioWake && gAmdGpioPresent && gFchSscVa != nullptr)
            ? detectAmdGpioWake(fchRead32(kAmdGpioPin0Off),
                                fchRead32(kAmdGpioPin54Off),
                                fchRead32(kAmdGpioWakeSts0Off),
                                fchRead32(kAmdGpioWakeSts1Off))
            : 0U;
        uint32_t curIrr[7] {};
        readIrrSnapshot(curIrr);
        const uint32_t irrDelta = computeIrrDelta(curIrr, irrSnap);

        wake = evaluateWakeStatus(curPm1, curGpe, irrDelta,
                                  gCfg.rtcWake, gCfg.strictWake,
                                  curGpioWake, gCfg.tmrWake);
        if (wake.shouldWake) {
            break;
        }
        if (viaPmDispatch && __atomic_load_n(&gWake[0].flag, __ATOMIC_ACQUIRE) != kWakeWaiting) {
            break;
        }

        const uint32_t t0 = ioIn32(pmTmr) & kPmTmrMask24;

        if (gCfg.testMs > 0U && gMwaitxAvail) {
            // Bounded AMD MWAITX timed wait (ECX=0x3): self-wakes amds0ix_test_ms with zero TMR_EN/IOAPIC dependency
            mwaitxUsed = true;
            doMonitorX(const_cast<const uint32_t *>(&gMwaitLine));
            doMwaitX(0x00U, kMwaitxEcxIntAndTimer, mwaitxSliceEbx);
        } else if (esc.mode == IdleMode::Mwait && gMwaitIbe) {
            doMonitor(const_cast<const uint32_t *>(&gMwaitLine));
            doMwait(0x00U, 0x01U); // Break on interrupt even with IF=0
        } else if (esc.mode == IdleMode::C2) {
            (void)ioIn8(static_cast<uint16_t>(gCStateBase + 1U));
            (void)ioIn8(pmTmr); // ACPI PM_TMR flush (Linux acpi_idle_do_entry)
        } else {
            ensurePc6Enabled();
            __asm__ volatile("wbinvd" ::: "memory"); // Match Linux acpi_idle_enter_s2idle() before C3
            (void)ioIn8(static_cast<uint16_t>(gCStateBase + 2U));
            (void)ioIn8(pmTmr); // ACPI PM_TMR flush (Linux acpi_idle_do_entry)
        }

        if (iters == 0U) {
            recordTrace(kTraceIdleFirstWake);
        }

        const uint32_t t1 = ioIn32(pmTmr) & kPmTmrMask24;
        const uint32_t dtTicks = (t1 - t0) & kPmTmrMask24;
        elapsedTicks += dtTicks;
        iters++;

        if (shouldTriggerTestWake(elapsedTicks, gCfg.testMs)) {
            testWake = true;
            break;
        }

        if (!esc.recordIteration(dtTicks)) {
            break;
        }

        if (iters > 10000000U) {
            break;
        }
    }

    recordTrace(kTraceWakeLoopExit);

    const uint32_t exitResp = pmcSendCmd(kSmuMsgOsHint, 0U);
    const uint32_t idlemaskAfter = (gPmcVa != nullptr) ? pmcRead32(gIdlemaskReg) : 0U;
    const uint64_t fchS0i3Us = readFchS0i3ResidencyUs();

    uint32_t dumpResp = 0U;
    if (gSmuMetricsVa != nullptr && !gCfg.noMetrics) {
        dumpResp = pmcSendCmd(kSmuMsgLogDumpData, 0U);
        if (dumpResp == kSmuRespOk) {
            copySmuMetricsFromDram(&gLastMetrics);
            gHasLastMetrics = true;
        }
    }

    recordTrace(kTraceSmuHintOff);

    if (gCfg.gpioWake && gAmdGpioPresent && gFchSscVa != nullptr) {
        gpioWakeSts0During = fchRead32(kAmdGpioWakeSts0Off);
        gpioWakeSts1During = fchRead32(kAmdGpioWakeSts1Off);
    }
    if (gpioPin0Saved) {
        fchWrite32(kAmdGpioPin0Off, pin0Upd.restoreW1cVal);
        (void)fchRead32(kAmdGpioPin0Off);
    }
    if (gpioPin54Saved) {
        fchWrite32(kAmdGpioPin54Off, pin54Upd.restoreW1cVal);
        (void)fchRead32(kAmdGpioPin54Off);
    }
    if (gpioPin0Saved || gpioPin54Saved) {
        fchWrite32(kAmdGpioMasterOff, fchRead32(kAmdGpioMasterOff) | kAmdGpioMasterEoiBit);
        (void)fchRead32(kAmdGpioMasterOff);
    }
    if (gpioSaved) {
        ioapicRestoreRte(kAmdGpioIrq, gpioOrigLo, gpioOrigHi);
    }
    if (sciSaved) {
        ioapicRestoreRte(sciIrq, sciOrigLo, sciOrigHi);
    }

    const uint32_t totalPmTmrTicks = ((ioIn32(pmTmr) & kPmTmrMask24) - sleepStartTmr) & kPmTmrMask24;

    if (!gCfg.rtcWake && pm1Evt != 0) {
        ioOut16(pm1Evt, kPm1RtcSts); // W1C any RTC_STS latched while masked before restoring RTC_EN
    }
    if (pm1EnPort != 0) {
        if (wake.pm1Wake == 0) {
            ioOut16(pm1EnPort, savedPm1En);
        } else {
            uint16_t restPm1En = static_cast<uint16_t>((ioIn16(pm1EnPort) & ~kPm1TmrEn) | (savedPm1En & kPm1TmrEn));
            if (!gCfg.rtcWake && (savedPm1En & kPm1RtcEn) != 0U) {
                restPm1En = static_cast<uint16_t>(restPm1En | kPm1RtcEn);
            }
            ioOut16(pm1EnPort, restPm1En);
        }
    }
    if (pm1Evt != 0 && wake.tmrWake) {
        ioOut16(pm1Evt, kPm1TmrSts);
    }

    gLastSummary.iters                 = iters;
    gLastSummary.pmTmrTicks            = totalPmTmrTicks;
    gLastSummary.fchS0i3ResidencyUs    = fchS0i3Us;
    gLastSummary.enterResp             = enterResp;
    gLastSummary.exitResp              = exitResp;
    gLastSummary.dumpResp              = dumpResp;
    gLastSummary.idlemaskBefore        = idlemaskBefore;
    gLastSummary.idlemaskAfter         = idlemaskAfter;
    gLastSummary.sciRteBefore          = sciOrigLo;
    gLastSummary.sciRteDuring          = sciDuringLo;
    gLastSummary.gpioRteBefore         = gpioOrigLo;
    gLastSummary.gpioRteDuring         = gpioDuringLo;
    gLastSummary.gpioPin0Before        = gpioPin0Orig;
    gLastSummary.gpioPin0During        = gpioPin0During;
    gLastSummary.gpioPin54Before       = gpioPin54Orig;
    gLastSummary.gpioPin54During       = gpioPin54During;
    gLastSummary.gpioWakeSts0Before    = gpioWakeSts0Before;
    gLastSummary.gpioWakeSts1Before    = gpioWakeSts1Before;
    gLastSummary.gpioWakeSts0During    = gpioWakeSts0During;
    gLastSummary.gpioWakeSts1During    = gpioWakeSts1During;
    gLastSummary.ecStsBefore           = ecStsBefore;
    gLastSummary.ecDrainedCount        = ecDrainedCount;
    gLastSummary.ecLastQuery           = ecLastQuery;
    gLastSummary.pm1EnDuring           = pm1EnDuring;
    gLastSummary.gpe0EnDuring          = gpe0EnDuring;
    gLastSummary.lps0EnterOkMask       = gLps0EnterOkMask;
    gLastSummary.lps0ExitOkMask        = gLps0ExitOkMask;
    gLastSummary.apC3Parked            = __atomic_load_n(&gApC3ParkedCount, __ATOMIC_ACQUIRE);
    gLastSummary.d3UnboundCount        = gD3SavedCount;
    gLastSummary.bspApicId             = bspApicId;
    gLastSummary.lps0ViaPlatformAction = __atomic_load_n(&gLps0EnteredInSleepAction, __ATOMIC_ACQUIRE);
    gLastSummary.wake                  = wake;
    gLastSummary.testWake              = testWake;
    gLastSummary.mwaitxUsed            = mwaitxUsed;
    gLastSummary.wakeTypePublished     = false;
    gLastSummary.lidOpenOnWake         = true;
    gLastSummary.spinAbort             = esc.abortedSpin;
    gLastSummary.valid                 = true;
}

static int amdPmIPIHandler(void *) {
    return 1;
}

static void amdPmCPUHalt(void) {
    __asm__ volatile("cli");
    x86_lcpu_t *lcpu = gXnuPm.GetMyLCPU ? gXnuPm.GetMyLCPU() : nullptr;
    if (lcpu == nullptr) {
        __asm__ volatile("cli; hlt");
        return;
    }
    const uint32_t cpu = lcpu->cpu_num;
    if (cpu >= kMaxCpus) {
        __asm__ volatile("cli; hlt");
        return;
    }

    if (cpu == 0U) {
        __atomic_store_n(&gWake[0].flag, kWakeWaiting, __ATOMIC_RELEASE);
        lcpu->state   = LCPU_HALT;
        lcpu->stopped = TRUE;

        bool expected = true;
        if (__atomic_load_n(&gInS0ix, __ATOMIC_ACQUIRE) &&
            __atomic_compare_exchange_n(&gHaltArmed, &expected, false, false,
                                          __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            runBspS0ixHalt(true);
        } else {
            __atomic_fetch_add(&gBspFallbackHalts, 1U, __ATOMIC_RELAXED);
            const uint16_t pmTmr = (gFadt != nullptr && gFadt->pmTimerBlock != 0U && gFadt->pmTimerBlock < 0x10000U)
                ? static_cast<uint16_t>(gFadt->pmTimerBlock) : kDefaultPmTmrPort;
            for (;;) {
                if (gXnuPm.InterruptPending && gXnuPm.InterruptPending()) {
                    break;
                }
                if (__atomic_load_n(&gWake[0].flag, __ATOMIC_ACQUIRE) != kWakeWaiting) {
                    break;
                }
                if (gMwaitIbe) {
                    doMonitor(const_cast<const uint32_t *>(&gWake[0].flag));
                    if ((!gXnuPm.InterruptPending || !gXnuPm.InterruptPending()) &&
                        __atomic_load_n(&gWake[0].flag, __ATOMIC_ACQUIRE) == kWakeWaiting) {
                        doMwait(0U, 1U);
                    }
                } else {
                    (void)ioIn8(static_cast<uint16_t>(gCStateBase + 1U));
                    (void)ioIn8(pmTmr);
                }
            }
        }

        __atomic_store_n(&gWake[0].flag, kWakeRunning, __ATOMIC_RELEASE);
        lcpu->state   = LCPU_RUN;
        lcpu->stopped = FALSE;
        return;
    }

    // Secondary AP offline halt (cpu_thread_halt): stay in 64-bit long mode and
    // wake straight into _i386_init_slave_fast via amdPmExitHalt + LAPIC PM IPI.
    __atomic_fetch_add(&gApHalts, 1U, __ATOMIC_RELAXED);
    if (__atomic_load_n(&gApC3ParkingArmed, __ATOMIC_ACQUIRE)) {
        __atomic_fetch_add(&gApC3ParkedCount, 1U, __ATOMIC_RELAXED);
    }
    __atomic_store_n(&gWake[cpu].flag, kWakeWaiting, __ATOMIC_RELEASE);
    lcpu->state   = LCPU_HALT;
    lcpu->stopped = TRUE;

    const bool useMwait = !gCfg.apC3 || (gCfg.mode == IdleMode::Mwait && gMwaitIbe);
    const uint16_t apPort = (gCfg.mode == IdleMode::C2)
        ? static_cast<uint16_t>(gCStateBase + 1U)
        : static_cast<uint16_t>(gCStateBase + 2U);
    const uint16_t pmTmr = (gFadt != nullptr && gFadt->pmTimerBlock != 0U && gFadt->pmTimerBlock < 0x10000U)
        ? static_cast<uint16_t>(gFadt->pmTimerBlock) : kDefaultPmTmrPort;
    bool didWbinvd = false;

    for (;;) {
        const uint32_t wf = __atomic_load_n(&gWake[cpu].flag, __ATOMIC_ACQUIRE);
        if (wf == kWakeGo) {
            break;
        }
        if (wf == kWakeOff || lcpu->state == LCPU_OFF) {
            for (;;) {
                __asm__ volatile("cli; hlt");
            }
        }
        if (useMwait && gMwaitIbe) {
            doMonitor(const_cast<const uint32_t *>(&gWake[cpu].flag));
            if (__atomic_load_n(&gWake[cpu].flag, __ATOMIC_ACQUIRE) == kWakeWaiting) {
                doMwait(0U, 1U);
            }
        } else if (useMwait) {
            (void)ioIn8(static_cast<uint16_t>(gCStateBase + 1U));
            (void)ioIn8(pmTmr);
        } else {
            if (gCfg.mode != IdleMode::C2) {
                ensurePc6Enabled();
                if (!didWbinvd) {
                    __asm__ volatile("wbinvd" ::: "memory");
                    didWbinvd = true;
                }
            }
            (void)ioIn8(apPort);
            (void)ioIn8(pmTmr);
        }
    }

    __atomic_store_n(&gWake[cpu].flag, kWakeRunning, __ATOMIC_RELEASE);
    lcpu->state   = LCPU_RUN;
    lcpu->stopped = FALSE;
    __atomic_fetch_add(&gApWakes, 1U, __ATOMIC_RELAXED);
}

static void sendPmWakeIpi(const x86_lcpu_t *lcpu) {
    if (gXnuPm.pmSendIPI != nullptr) {
        gXnuPm.pmSendIPI(static_cast<int>(lcpu->cpu_num));
        return;
    }
    sendDirectLapicIpi(lcpu->pnum, gLapicPmVec);
}

static kern_return_t amdPmExitHalt(x86_lcpu_t *lcpu) {
    if (lcpu == nullptr || lcpu->state != LCPU_HALT) {
        return KERN_FAILURE;
    }
    const uint32_t cpu = lcpu->cpu_num;
    if (cpu >= kMaxCpus) {
        return KERN_FAILURE;
    }
    uint32_t expected = kWakeWaiting;
    if (!__atomic_compare_exchange_n(&gWake[cpu].flag, &expected, kWakeGo,
                                     false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        if (expected != kWakeGo) {
            return KERN_FAILURE;
        }
    }
    sendPmWakeIpi(lcpu);
    return KERN_SUCCESS;
}

static kern_return_t amdPmExitHaltToOff(x86_lcpu_t *lcpu) {
    if (lcpu == nullptr) {
        return KERN_FAILURE;
    }
    const uint32_t cpu = lcpu->cpu_num;
    if (cpu >= kMaxCpus) {
        return KERN_FAILURE;
    }
    lcpu->state = LCPU_OFF;
    __atomic_store_n(&gWake[cpu].flag, kWakeOff, __ATOMIC_RELEASE);
    sendPmWakeIpi(lcpu);
    return KERN_SUCCESS;
}

static void hookPmCPUHalt(uint32_t reason) {
    if (__atomic_load_n(&gPmRegistered, __ATOMIC_ACQUIRE)) {
        FunctionCast(hookPmCPUHalt, orgPmCPUHalt)(reason);
        return;
    }
    // Fallback Lilu hook when amds0ix_pmreg=0 (or another PM kext registered _pmDispatch)
    if (reason == 0U &&
        gCfg.apC3 &&
        gCpuHaltStateOff != 0U &&
        __atomic_load_n(&gHwReady, __ATOMIC_ACQUIRE) == 2 &&
        __atomic_load_n(&gApC3ParkingArmed, __ATOMIC_ACQUIRE)) {
        __asm__ volatile("cli");
        const uint16_t apPort = (gCfg.mode == IdleMode::C2)
            ? static_cast<uint16_t>(gCStateBase + 1U)
            : static_cast<uint16_t>(gCStateBase + 2U);
        const uint16_t pmTmr = (gFadt != nullptr && gFadt->pmTimerBlock != 0U && gFadt->pmTimerBlock < 0x10000U)
            ? static_cast<uint16_t>(gFadt->pmTimerBlock) : kDefaultPmTmrPort;
        const bool useMwait = (gCfg.mode == IdleMode::Mwait && gMwaitIbe);
        __atomic_fetch_add(&gApC3ParkedCount, 1U, __ATOMIC_RELAXED);
        uint8_t *cdp = nullptr;
        __asm__ volatile("movq %%gs:0, %0" : "=r"(cdp));
        __asm__ volatile("wbinvd" ::: "memory");
        __atomic_store_n(reinterpret_cast<volatile uint32_t *>(cdp + gCpuHaltStateOff), 1U, __ATOMIC_RELEASE);
        __asm__ volatile("wbinvd" ::: "memory");
        for (;;) {
            if (useMwait) {
                doMonitor(const_cast<const uint32_t *>(&gMwaitLine));
                doMwait(0x00U, 0x00U);
            } else {
                ensurePc6Enabled();
                (void)ioIn8(apPort);
                (void)ioIn8(pmTmr);
            }
        }
    }

    // Only intercept the single BSP PM_HALT_SLEEP (3) transition per S0ix cycle.
    bool expected = true;
    if (reason != 3 ||
        !__atomic_load_n(&gInS0ix, __ATOMIC_ACQUIRE) ||
        !__atomic_compare_exchange_n(&gHaltArmed, &expected, false, false,
                                      __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        FunctionCast(hookPmCPUHalt, orgPmCPUHalt)(reason);
        return;
    }

    runBspS0ixHalt(false);
}

static uint32_t hookGetSystemStateForSleepType(void *self, uint32_t sleepType) {
    const uint32_t state = FunctionCast(hookGetSystemStateForSleepType, orgGetSystemStateForSleepType)(self, sleepType);
    if (__atomic_load_n(&gHwReady, __ATOMIC_ACQUIRE) != 2U) {
        return state;
    }
    const uint32_t mapped = remapAcpiSleepState(sleepType, state);
    if (mapped != state && gCfg.debug) {
        SYSLOG("amds0ix", "getSystemStateForSleepType(%u): S%u -> S%u (s2idle)",
               sleepType, state, mapped);
    }
    return mapped;
}

static bool prepareHardwareForSleep() {
    __atomic_store_n(&gInitStopped, true, __ATOMIC_RELEASE);
    if (gInitCall != nullptr) {
        thread_call_cancel_wait(gInitCall);
    }
    if (gFullWakeCall != nullptr) {
        thread_call_cancel(gFullWakeCall);
    }
    if (__atomic_load_n(&gHwReady, __ATOMIC_ACQUIRE) != 2 ||
        (!gCfg.noPmc && gPmcVa == nullptr) ||
        (!gCfg.noLps0 && gPepDev == nullptr)) {
        (void)initHardwareStep();
    }
    return __atomic_load_n(&gHwReady, __ATOMIC_ACQUIRE) == 2U;
}

static bool isNonS0SystemSleepType() {
    IOPMrootDomain *rootDomain = IOService::getPMRootDomain();
    if (rootDomain == nullptr) {
        return false;
    }
    OSNumber *num = OSDynamicCast(OSNumber, rootDomain->getProperty("IOPMSystemSleepType"));
    if (num == nullptr) {
        return false;
    }
    const uint32_t st = num->unsigned32BitValue();
    return (st == 4U || st == 5U || st == 6U);
}

static void onPlatformSleepAction() {
    // All secondary CPUs are still online, interrupts are enabled, and AppleACPIEC
    // workloop is fully responsive (unlike inside sleepPlatform()).
    if (isNonS0SystemSleepType()) {
        __atomic_store_n(&gLps0EnteredInSleepAction, false, __ATOMIC_RELEASE);
        return;
    }
    recordTrace(kTraceSleepAction);
    if (!prepareHardwareForSleep()) {
        __atomic_store_n(&gApC3ParkingArmed, false, __ATOMIC_RELEASE);
        __atomic_store_n(&gLps0EnteredInSleepAction, false, __ATOMIC_RELEASE);
        SYSLOG("amds0ix", "platform resources incomplete; leaving firmware sleep path unchanged");
        return;
    }

    gLastSummary.valid = false;
    gHasLastMetrics    = false;
    gLps0ExitOkMask    = 0U;
    gWakeTypePublished = false;
    gLastLidOpen       = true;
    __atomic_store_n(&gLps0EnteredInSleepAction, false, __ATOMIC_RELEASE);

    suspendKbdBacklightIfOn();
    clearStoppedHpetMatches();
    enterUnboundPciD3();
    suspendNvidiaGpuPm();
    recordTrace(kTraceD3Entered);
    lps0Enter(true);
    __atomic_store_n(&gApC3ParkedCount, 0U, __ATOMIC_RELEASE);
    __atomic_store_n(&gApC3ParkingArmed, true, __ATOMIC_RELEASE);
    __atomic_store_n(&gLps0EnteredInSleepAction, true, __ATOMIC_RELEASE);
}

static void finishS0ixWakeActions() {
    lps0Exit(true);
    restoreUnboundPciD3();
    resumeNvidiaGpuPm();
    restoreKbdBacklightIfSaved();
    gLastSummary.lps0ExitOkMask = gLps0ExitOkMask;
    // Set IOPMrootDomain["Wake Type"] = "User" synchronously BEFORE powerChangeDone(SLEEP_STATE)
    // evaluates darkWakeExit on xnu-12377 (Tahoe), avoiding the DarkWake black-screen detour.
    publishWakeTypeUserIfNeeded();
    // Publish telemetry + wake1..5 + CMOS 0xAF synchronously BEFORE drivers (NVRM) resume
    // so diagnostics are never lost even if a downstream GPU resume hangs or panics.
    publishSleepTelemetry();
    // Defer GPIO _EVT and fallback reportUserInput() until after IOPlatformWakeAction returns.
    scheduleTelemetryPublish();
}

static void onPlatformWakeAction() {
    // All secondary CPUs have resumed and interrupts are enabled, before drivers wake.
    __atomic_store_n(&gApC3ParkingArmed, false, __ATOMIC_RELEASE);
    recordTrace(kTraceWakeAction);
    if (__atomic_load_n(&gLps0EnteredInSleepAction, __ATOMIC_ACQUIRE)) {
        finishS0ixWakeActions();
        __atomic_store_n(&gLps0EnteredInSleepAction, false, __ATOMIC_RELEASE);
    }
}

static void hookSleepPlatform(void *self) {
    recordTrace(kTraceSleepPlatform);
    const bool handledByAction = __atomic_load_n(&gLps0EnteredInSleepAction, __ATOMIC_ACQUIRE);

    if (!handledByAction) {
        if (!prepareHardwareForSleep()) {
            SYSLOG("amds0ix", "platform resources incomplete; leaving firmware sleep path unchanged");
            FunctionCast(hookSleepPlatform, orgSleepPlatform)(self);
            return;
        }
    }
    if (__atomic_load_n(&gHwReady, __ATOMIC_ACQUIRE) != 2U) {
        SYSLOG("amds0ix", "platform resources became unavailable; leaving firmware sleep path unchanged");
        FunctionCast(hookSleepPlatform, orgSleepPlatform)(self);
        return;
    }

    if (!handledByAction) {
        gLastSummary.valid = false;
        gHasLastMetrics    = false;
        gLps0ExitOkMask    = 0U;
        gWakeTypePublished = false;
        gLastLidOpen       = true;
        suspendKbdBacklightIfOn();
        clearStoppedHpetMatches();
        enterUnboundPciD3();
        suspendNvidiaGpuPm();
        recordTrace(kTraceD3Entered);
        lps0Enter(true);
        __atomic_store_n(&gApC3ParkedCount, 0U, __ATOMIC_RELEASE);
        __atomic_store_n(&gApC3ParkingArmed, true, __ATOMIC_RELEASE);
    }

    __atomic_store_n(&gHaltArmed, true, __ATOMIC_RELEASE);
    __atomic_store_n(&gInS0ix, true, __ATOMIC_RELEASE);

    FunctionCast(hookSleepPlatform, orgSleepPlatform)(self);

    __atomic_store_n(&gApC3ParkingArmed, false, __ATOMIC_RELEASE);
    __atomic_store_n(&gInS0ix, false, __ATOMIC_RELEASE);
    __atomic_store_n(&gHaltArmed, false, __ATOMIC_RELEASE);
    recordTrace(kTraceSleepPlatformExit);

    if (!handledByAction) {
        finishS0ixWakeActions();
    }
}

// -----------------------------------------------------------------------------
// Config Parsing & Lilu Entry Points
// -----------------------------------------------------------------------------

static void parseBoolArg(const char *arg, bool *dst, bool defaultVal) {
    uint32_t val = 0;
    if (PE_parse_boot_argn(arg, &val, sizeof(val))) {
        *dst = (val != 0U);
    } else if (checkKernelArgument(arg)) {
        *dst = defaultVal;
    }
}

static void parseBootArgs() {
    parseBoolArg("amds0ixdbg", &gCfg.debug, true);
    if (checkKernelArgument("-amds0ixdbg")) {
        gCfg.debug = true;
    }
    parseBoolArg("amds0ix_nolps0", &gCfg.noLps0, true);
    parseBoolArg("amds0ix_nopmc", &gCfg.noPmc, true);
    parseBoolArg("amds0ix_nometrics", &gCfg.noMetrics, true);
    parseBoolArg("amds0ix_ec_wake", &gCfg.ecWake, true);
    parseBoolArg("amds0ix_gpio_wake", &gCfg.gpioWake, true);
    parseBoolArg("amds0ix_apc3", &gCfg.apC3, true);
    parseBoolArg("amds0ix_d3unbound", &gCfg.d3Unbound, true);
    parseBoolArg("amds0ix_rtc_wake", &gCfg.rtcWake, true);
    parseBoolArg("amds0ix_strict_wake", &gCfg.strictWake, true);
    parseBoolArg("amds0ix_tmr_wake", &gCfg.tmrWake, true);
    parseBoolArg("amds0ix_pmreg", &gCfg.pmReg, true);
    parseBoolArg("amds0ix_kbdbl", &gCfg.kbdBl, true);
    parseBoolArg("amds0ix_ec_drain", &gCfg.ecDrain, true);
    parseBoolArg("amds0ix_pc6", &gCfg.pc6, true);
    parseBoolArg("amds0ix_hpet_fix", &gCfg.hpetFix, true);
    parseBoolArg("amds0ix_d3igpu", &gCfg.d3Igfx, true);
    parseBoolArg("amds0ix_d3nvaudio", &gCfg.d3NvidiaAudio, true);
    parseBoolArg("amds0ix_userinput", &gCfg.userInput, true);

    uint32_t testMsArg = 0;
    if (PE_parse_boot_argn("amds0ix_test_ms", &testMsArg, sizeof(testMsArg))) {
        gCfg.testMs = clampTestWakeMs(testMsArg);
    }

    uint32_t tmp = 0;
    if (PE_parse_boot_argn("amds0ix_cstate_port", &tmp, sizeof(tmp)) && tmp > 0 && tmp < 0x10000U) {
        gCfg.overrideCStatePort = static_cast<uint16_t>(tmp);
    }

    uint32_t traceArg = 0;
    if (PE_parse_boot_argn("amds0ix_trace", &traceArg, sizeof(traceArg)) && isValidTraceIndex(traceArg)) {
        gCfg.traceIndex = static_cast<uint8_t>(traceArg);
    }

    char nvGpuPmStr[16] {};
    if (PE_parse_boot_argn("amds0ix_nvgpu_pm", nvGpuPmStr, sizeof(nvGpuPmStr))) {
        gCfg.nvGpuPm = parseNvGpuPmMode(nvGpuPmStr);
    }

    char modeStr[16] {};
    if (PE_parse_boot_argn("amds0ix_mode", modeStr, sizeof(modeStr))) {
        if (strcmp(modeStr, "c2") == 0) {
            gCfg.mode = IdleMode::C2;
        } else if (strcmp(modeStr, "mwait") == 0) {
            gCfg.mode = IdleMode::Mwait;
        } else {
            gCfg.mode = IdleMode::C3;
        }
    }
}

static void tryRegisterPmDispatch() {
    if (!gCfg.pmReg ||
        !__atomic_load_n(&gPmSymbolsSolved, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&gPlatformActionStarted, __ATOMIC_ACQUIRE)) {
        return;
    }
    bool expected = false;
    if (!__atomic_compare_exchange_n(&gPmRegAttempted, &expected, true, false,
                                      __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return;
    }
    if (gFnPmKextRegister == nullptr || gPtrPmDispatch == nullptr) {
        return;
    }
    if (*gPtrPmDispatch != nullptr) {
        SYSLOG("amds0ix", "_pmDispatch already registered by another PM kext; skipping pmKextRegister(102)");
        return;
    }

    ensureCpuAndLapicInitOnce();
    for (uint32_t i = 0; i < kMaxCpus; ++i) {
        gWake[i].flag = kWakeRunning;
    }
    bzero(&gPmDispatch, sizeof(gPmDispatch));
    bzero(&gXnuPm, sizeof(gXnuPm));
    gPmDispatch.MachineIdle   = nullptr; // Keep stock runtime idle / Ryzen CPPC untouched
    gPmDispatch.pmCPUHalt     = amdPmCPUHalt;
    gPmDispatch.exitHalt      = amdPmExitHalt;
    gPmDispatch.exitHaltToOff = amdPmExitHaltToOff;
    gPmDispatch.pmIPIHandler  = amdPmIPIHandler;

    gFnPmKextRegister(PM_DISPATCH_VERSION, &gPmDispatch, &gXnuPm);
    if (gXnuPm.initComplete) {
        gXnuPm.initComplete();
    }
    __atomic_store_n(&gPmRegistered, true, __ATOMIC_RELEASE);
    gPmHaltRouted = true;
    SYSLOG("amds0ix", "registered native XNU pmKextRegister(v%u) fast AP resume (lapicVec=0x%02x sendIpi=%d x2apic=%d)",
           PM_DISPATCH_VERSION, gLapicPmVec, gXnuPm.pmSendIPI != nullptr ? 1 : 0, gX2apic ? 1 : 0);
}

static void onPatcherLoad(void * /*user*/, KernelPatcher &patcher) {
    const mach_vm_address_t haltAddr = patcher.solveSymbol(KernelPatcher::KernelID, "_pmCPUHalt");
    if (haltAddr != 0) {
        gCpuHaltStateOff = extractCpuHaltStateOffset(reinterpret_cast<const uint8_t *>(haltAddr), 0x90U);
        SYSLOG("amds0ix", "resolved _pmCPUHalt cpu_halt_state offset=0x%x", gCpuHaltStateOff);
    } else {
        SYSLOG("amds0ix", "warning: _pmCPUHalt solveSymbol pre-scan failed (%d)", patcher.getError());
        patcher.clearError();
    }

    const mach_vm_address_t lapicBaseAddr = patcher.solveSymbol(KernelPatcher::KernelID, "_lapic_interrupt_base");
    if (lapicBaseAddr != 0) {
        const int baseVec = *reinterpret_cast<const int *>(lapicBaseAddr);
        if (baseVec > 0 && baseVec <= 0xE0) {
            gLapicPmVec = static_cast<uint8_t>(baseVec + kLapicPmVecOffset);
        }
    } else {
        patcher.clearError();
    }

    const mach_vm_address_t ruiAddr = patcher.solveSymbol(KernelPatcher::KernelID, "__ZN14IOPMrootDomain15reportUserInputEv");
    if (ruiAddr != 0) {
        gFnReportUserInput = reinterpret_cast<ReportUserInputFn>(ruiAddr);
    } else {
        patcher.clearError();
    }

    if (gCfg.pmReg) {
        const mach_vm_address_t regAddr    = patcher.solveSymbol(KernelPatcher::KernelID, "_pmKextRegister");
        const mach_vm_address_t unregAddr  = patcher.solveSymbol(KernelPatcher::KernelID, "_pmUnRegister");
        const mach_vm_address_t dispPtrAddr = patcher.solveSymbol(KernelPatcher::KernelID, "_pmDispatch");
        if (regAddr != 0 && dispPtrAddr != 0) {
            gFnPmKextRegister = reinterpret_cast<PmKextRegisterFn>(regAddr);
            gFnPmUnRegister   = reinterpret_cast<PmUnRegisterFn>(unregAddr);
            gPtrPmDispatch    = reinterpret_cast<pmDispatch_t **>(dispPtrAddr);
            __atomic_store_n(&gPmSymbolsSolved, true, __ATOMIC_RELEASE);
            tryRegisterPmDispatch();
        } else {
            SYSLOG("amds0ix", "warning: pmKextRegister symbols unavailable (%d), falling back to _pmCPUHalt hook",
                   patcher.getError());
            patcher.clearError();
        }
    }

    KernelPatcher::RouteRequest req("_pmCPUHalt", hookPmCPUHalt, orgPmCPUHalt);
    if (!patcher.routeMultiple(KernelPatcher::KernelID, &req, 1)) {
        SYSLOG("amds0ix", "failed to route _pmCPUHalt (%d)", patcher.getError());
        patcher.clearError();
    } else {
        gPmHaltRouted = true;
    }
}

static void onKextLoad(void * /*user*/, KernelPatcher &patcher, size_t index,
                       mach_vm_address_t address, size_t size) {
    if (index != kextACPI.loadIndex) {
        return;
    }

    const mach_vm_address_t fadtAddr = patcher.solveSymbol(index, "_AcpiGbl_FADT", address, size);
    if (fadtAddr != 0) {
        gFadt = reinterpret_cast<const AcpiFadtLayout *>(fadtAddr);
        SYSLOG("amds0ix", "FADT sci=%u pm1a=0x%x tmr=0x%x gpe0=0x%x flags=0x%x tmr32=%d",
               gFadt->sciInterrupt, gFadt->pm1aEventBlock,
               gFadt->pmTimerBlock, gFadt->gpe0Block,
               gFadt->flags, ((gFadt->flags & kFadtFlagTmrValExt) != 0U) ? 1 : 0);
    } else {
        SYSLOG("amds0ix", "warning: _AcpiGbl_FADT not resolved (%d)", patcher.getError());
        patcher.clearError();
    }

    KernelPatcher::RouteRequest requests[] {
        {
            "__ZN23AppleACPIPlatformExpert26getSystemStateForSleepTypeEj",
            hookGetSystemStateForSleepType,
            orgGetSystemStateForSleepType
        },
        {
            "__ZN23AppleACPIPlatformExpert13sleepPlatformEv",
            hookSleepPlatform,
            orgSleepPlatform
        }
    };

    if (!patcher.routeMultiple(index, requests, arrsize(requests), address, size)) {
        SYSLOG("amds0ix", "failed to route AppleACPIPlatform (%d)", patcher.getError());
        patcher.clearError();
    } else {
        gAcpiRouted = true;
        SYSLOG("amds0ix", "routed AppleACPIPlatform S0ix sleep/wake hooks");
    }
}

static void startPlugin() {
    parseBootArgs();

    if (!isAmdCpu()) {
        SYSLOG("amds0ix", "non-AMD CPU detected, plugin idle");
        return;
    }

    lilu.onPatcherLoadForce(onPatcherLoad);
    lilu.onKextLoadForce(&kextACPI, 1, onKextLoad);

    gPublishCall  = thread_call_allocate(deferredPublishCallback, nullptr);
    gFullWakeCall = thread_call_allocate(deferredFullWakeCallback, nullptr);
    gInitCall     = thread_call_allocate(deferredInitCallback, nullptr);
    if (gInitCall != nullptr) {
        uint64_t deadline = 0;
        clock_interval_to_deadline(5000, kMillisecondScale, &deadline);
        thread_call_enter_delayed(gInitCall, deadline);
    }
}

} // namespace

class EXPORT AMDS0ixPlatformAction : public IOService {
    OSDeclareDefaultStructors(AMDS0ixPlatformAction)

public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    IOReturn callPlatformFunction(const OSSymbol *functionName, bool waitForFunction,
                                  void *param1, void *param2, void *param3, void *param4) override;
};

OSDefineMetaClassAndStructors(AMDS0ixPlatformAction, IOService)

bool AMDS0ixPlatformAction::start(IOService *provider) {
    if (!isAmdCpu() || checkKernelArgument("-amds0ixoff")) {
        return false;
    }
    if (!IOService::start(provider)) {
        return false;
    }
    setProperty("IOPlatformSleepAction",   100000ULL, 32);
    setProperty("IOPlatformWakeAction",    100000ULL, 32);
    setProperty("IOPlatformQuiesceAction", 100000ULL, 32);
    setProperty("IOPlatformActiveAction",  100000ULL, 32);
    __atomic_store_n(&gPlatformActionsRegistered, true, __ATOMIC_RELEASE);
    __atomic_store_n(&gPlatformActionStarted, true, __ATOMIC_RELEASE);
    tryRegisterPmDispatch();
    if (__atomic_load_n(&gPmRegistered, __ATOMIC_ACQUIRE) &&
        __atomic_load_n(&gHwReady, __ATOMIC_ACQUIRE) != 2U) {
        (void)initHardwareStep();
    }
    registerService();
    if (__atomic_load_n(&gHwReady, __ATOMIC_ACQUIRE) == 2) {
        (void)publishBootTelemetry();
    }
    SYSLOG("amds0ix", "AMDS0ixPlatformAction registered Sleep/Wake/Quiesce/Active actions (prio=100000)");
    return true;
}

void AMDS0ixPlatformAction::stop(IOService *provider) {
    __atomic_store_n(&gPlatformActionsRegistered, false, __ATOMIC_RELEASE);
    if (__atomic_load_n(&gPmRegistered, __ATOMIC_ACQUIRE) && gFnPmUnRegister != nullptr) {
        __atomic_store_n(&gPmRegistered, false, __ATOMIC_RELEASE);
        gFnPmUnRegister(&gPmDispatch);
        __atomic_store_n(&gPmRegAttempted, false, __ATOMIC_RELEASE);
    }
    IOService::stop(provider);
}

IOReturn AMDS0ixPlatformAction::callPlatformFunction(const OSSymbol *functionName, bool waitForFunction,
                                                     void *param1, void *param2, void *param3, void *param4) {
    if (functionName != nullptr) {
        if (functionName->isEqualTo("IOPlatformSleepAction")) {
            onPlatformSleepAction();
            return kIOReturnSuccess;
        }
        if (functionName->isEqualTo("IOPlatformWakeAction")) {
            onPlatformWakeAction();
            return kIOReturnSuccess;
        }
        if (functionName->isEqualTo("IOPlatformQuiesceAction")) {
            return kIOReturnSuccess;
        }
        if (functionName->isEqualTo("IOPlatformActiveAction")) {
            return kIOReturnSuccess;
        }
    }
    return IOService::callPlatformFunction(functionName, waitForFunction, param1, param2, param3, param4);
}

static const char *bootargOff[] {
    "-amds0ixoff"
};

static const char *bootargDebug[] {
    "-amds0ixdbg"
};

static const char *bootargBeta[] {
    "-amds0ixbeta"
};

PluginConfiguration ADDPR(config) {
    xStringify(PRODUCT_NAME),
    parseModuleVersion(xStringify(MODULE_VERSION)),
    LiluAPI::AllowNormal,
    bootargOff,
    arrsize(bootargOff),
    bootargDebug,
    arrsize(bootargDebug),
    bootargBeta,
    arrsize(bootargBeta),
    KernelVersion::Sonoma,
    KernelVersion::Tahoe,
    []() {
        startPlugin();
    }
};
