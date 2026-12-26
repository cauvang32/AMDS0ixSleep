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
 *   3. Intercepts _pmCPUHalt(3) with interrupts masked (IF=0), clears stale
 *      GPE0/PM1 status bits, sends AMD Phoenix PMC SMU_MSG_OS_HINT(1), halts
 *      CPU0 in deep C3/C2/MWAIT while polling PM1_STS, GPE0 (EC GPE 0x4), and
 *      LAPIC IRR for external wake interrupts, sends SMU_MSG_OS_HINT(0) on wake,
 *      and returns cleanly into XNU.
 */

#include <Headers/plugin_start.hpp>
#include <Headers/kern_api.hpp>
#include <Headers/kern_util.hpp>

#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <IOKit/acpi/IOACPIPlatformDevice.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSNumber.h>
#include <machine/machine_routines.h>

extern "C" {
#include <kern/clock.h>
#include <kern/thread_call.h>
}

#include "AMDS0ixSleep.hpp"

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

static inline void ioOut8(uint16_t port, uint8_t val) {
    __asm__ volatile("outb %0, %1" :: "a"(val), "Nd"(port));
}

static inline uint64_t rdmsr64(uint32_t msr) {
    uint32_t lo = 0, hi = 0;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return (static_cast<uint64_t>(hi) << 32) | lo;
}

static inline void cpuid4(uint32_t leaf, uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d) {
    __asm__ volatile("cpuid" : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d) : "a"(leaf), "c"(0));
}

static inline void doMonitor(const void *addr) {
    __asm__ volatile("monitor" :: "a"(addr), "c"(0), "d"(0));
}

static inline void doMwait(uint32_t hintEax, uint32_t ecxExt) {
    __asm__ volatile("mwait" :: "a"(hintEax), "c"(ecxExt));
}

// -----------------------------------------------------------------------------
// Global State (populated before sleep; safe with IF=0 during _pmCPUHalt)
// -----------------------------------------------------------------------------

static Config gCfg {};

static volatile uint8_t gHwReady = 0;
static volatile bool    gInS0ix  = false;

// Cacheline-aligned scratch word for MONITOR/MWAIT
alignas(64) static volatile uint32_t gMwaitLine = 0;

// ACPI / FADT
static const AcpiFadtLayout *gFadt = nullptr;

// LPS0 PEP Device & supported _DSM function bitmasks
static IOACPIPlatformDevice *gPepDev   = nullptr;
static uint32_t              gMsftMask = 0;
static uint32_t              gMsftRev  = 0;
static uint32_t              gAmdMask  = 0;

// AMD PMC Mailbox MMIO
static IOMemoryMap      *gPmcMap  = nullptr;
static volatile uint8_t *gPmcVa   = nullptr;
static uint32_t          gMsgReg  = kPhoenixMsgReg;
static uint32_t          gRespReg = kPhoenixRespReg;
static uint32_t          gArgReg  = kPhoenixArgReg;

// LAPIC IRR Monitoring
static bool              gX2apic   = false;
static IOMemoryMap      *gLapicMap = nullptr;
static volatile uint8_t *gLapicVa  = nullptr;

// CPU C-state & MWAIT Capabilities
static uint16_t gCStateBase = kDefaultCStateBase;
static bool     gMwaitIbe   = false;

// Deferred init timer
static thread_call_t gInitCall = nullptr;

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
// Hardware Probe Helpers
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

static IOACPIPlatformDevice *findPepDevice() {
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
        bool match = false;
        if (OSString *hid = OSDynamicCast(OSString, acpi->getProperty("_HID"))) {
            if (hid->isEqualTo("AMDI0009") || hid->isEqualTo("AMDI0005") ||
                hid->isEqualTo("AMDI0007") || hid->isEqualTo("PNP0D80")) {
                match = true;
            }
        }
        if (!match) {
            const char *name = acpi->getName();
            if (name != nullptr && (strcmp(name, "PEP") == 0 || strcmp(name, "PEP_") == 0)) {
                match = true;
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

        gMsgReg  = kPhoenixMsgReg;
        gRespReg = kPhoenixRespReg;
        gArgReg  = kPhoenixArgReg;

        SYSLOG("amds0ix", "mapped AMD PMC (pci=1022:%04x phys=0x%llx)", devId, mmioPhys);
        ok = true;
        break;
    }
    iter->release();
    return ok;
}

static void initHardwareOnce() {
    uint8_t expected = 0;
    if (!__atomic_compare_exchange_n(&gHwReady, &expected, 1, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        while (__atomic_load_n(&gHwReady, __ATOMIC_ACQUIRE) == 1) {
            IOSleep(1);
        }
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
    }

    const uint64_t apicBase = rdmsr64(kMsrApicBase);
    gX2apic = ((apicBase & kApicBaseX2Apic) != 0);
    if (!gX2apic) {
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

    if (!gCfg.noPmc) {
        initPmcMailbox();
    }

    if (!gCfg.noLps0) {
        gPepDev = findPepDevice();
        if (gPepDev != nullptr) {
            gMsftMask = evalDsmMask(gPepDev, kUuidMsftLps0, 0);
            gMsftRev  = 0;
            const uint32_t msftMaskR2 = evalDsmMask(gPepDev, kUuidMsftLps0, 2);
            if ((msftMaskR2 & (1U << kMsftFnEntry)) != 0 &&
                (gMsftMask & (1U << kMsftFnEntry)) == 0) {
                gMsftMask = msftMaskR2;
                gMsftRev  = 2;
            }
            gAmdMask = evalDsmMask(gPepDev, kUuidAmdLps0, 0);
            SYSLOG("amds0ix", "LPS0 PEP=%s msftMask(rev%u)=0x%x amdMask=0x%x",
                   gPepDev->getName(), gMsftRev, gMsftMask, gAmdMask);
        } else {
            SYSLOG("amds0ix", "LPS0 PEP device (AMDI0009/PNP0D80) not found");
        }
    }

    SYSLOG("amds0ix", "hw init done: cstate_base=0x%x mode=%u mwait_ibe=%d x2apic=%d pmc=%d",
           gCStateBase, static_cast<unsigned>(gCfg.mode), gMwaitIbe ? 1 : 0,
           gX2apic ? 1 : 0, (gPmcVa != nullptr) ? 1 : 0);

    __atomic_store_n(&gHwReady, 2, __ATOMIC_RELEASE);
}

static void deferredInitCallback(thread_call_param_t, thread_call_param_t) {
    initHardwareOnce();
}

// -----------------------------------------------------------------------------
// LPS0 Entry / Exit (called with interrupts enabled around sleepPlatform)
// -----------------------------------------------------------------------------

static void lps0Enter() {
    if (gCfg.noLps0 || gPepDev == nullptr) {
        return;
    }
    if ((gMsftMask & (1U << kMsftFnEntry)) != 0) {
        if (gMsftMask & (1U << kMsftFnDisplayOff)) {
            evalDsmFn(gPepDev, kUuidMsftLps0, gMsftRev, kMsftFnDisplayOff);
        }
        if (gMsftMask & (1U << kMsftFnMsEntry)) {
            evalDsmFn(gPepDev, kUuidMsftLps0, gMsftRev, kMsftFnMsEntry);
        }
        evalDsmFn(gPepDev, kUuidMsftLps0, gMsftRev, kMsftFnEntry);
    } else if ((gAmdMask & (1U << kAmdFnEntry)) != 0) {
        if (gAmdMask & (1U << kAmdFnDisplayOff)) {
            evalDsmFn(gPepDev, kUuidAmdLps0, 0, kAmdFnDisplayOff);
        }
        evalDsmFn(gPepDev, kUuidAmdLps0, 0, kAmdFnEntry);
    }
}

static void lps0Exit() {
    if (gCfg.noLps0 || gPepDev == nullptr) {
        return;
    }
    if ((gMsftMask & (1U << kMsftFnExit)) != 0) {
        evalDsmFn(gPepDev, kUuidMsftLps0, gMsftRev, kMsftFnExit);
        if (gMsftMask & (1U << kMsftFnMsExit)) {
            evalDsmFn(gPepDev, kUuidMsftLps0, gMsftRev, kMsftFnMsExit);
        }
        if (gMsftMask & (1U << kMsftFnDisplayOn)) {
            evalDsmFn(gPepDev, kUuidMsftLps0, gMsftRev, kMsftFnDisplayOn);
        }
    } else if ((gAmdMask & (1U << kAmdFnExit)) != 0) {
        evalDsmFn(gPepDev, kUuidAmdLps0, 0, kAmdFnExit);
        if (gAmdMask & (1U << kAmdFnDisplayOn)) {
            evalDsmFn(gPepDev, kUuidAmdLps0, 0, kAmdFnDisplayOn);
        }
    }
}

// -----------------------------------------------------------------------------
// IF=0 Safe Helpers inside _pmCPUHalt(3)
// -----------------------------------------------------------------------------

static inline uint32_t pmcRead32(uint32_t off) {
    return *reinterpret_cast<volatile uint32_t *>(gPmcVa + off);
}

static inline void pmcWrite32(uint32_t off, uint32_t val) {
    *reinterpret_cast<volatile uint32_t *>(gPmcVa + off) = val;
}

static bool pmcWaitReady(uint32_t timeoutUs) {
    for (uint32_t i = 0; i < timeoutUs; ++i) {
        if (pmcRead32(gRespReg) != 0) {
            return true;
        }
        IODelay(1);
    }
    return (pmcRead32(gRespReg) != 0);
}

static uint32_t pmcSendOsHint(uint32_t sleepArg) {
    if (gPmcVa == nullptr) {
        return 0;
    }
    if (!pmcWaitReady(100000U)) {
        return 0xFFFFFFFFU;
    }
    pmcWrite32(gRespReg, 0);
    pmcWrite32(gArgReg, sleepArg);
    pmcWrite32(gMsgReg, kSmuMsgOsHint);
    if (!pmcWaitReady(100000U)) {
        return 0xFFFFFFFEU;
    }
    return pmcRead32(gRespReg);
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

// -----------------------------------------------------------------------------
// Hook Implementations
// -----------------------------------------------------------------------------

static void hookPmCPUHalt(uint32_t reason) {
    // Only intercept PM_HALT_SLEEP (3) during active S0ix sleep; preserve all other halts
    if (reason != 3 || !__atomic_load_n(&gInS0ix, __ATOMIC_ACQUIRE)) {
        FunctionCast(hookPmCPUHalt, orgPmCPUHalt)(reason);
        return;
    }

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
            ioOut16(pm1EnPort, savedPm1En | kPm1PwrBtnSts); // Keep PWRBTN_EN armed
        }
    }

    if (gCfg.ecWake && gpe0 != 0 && gpeLen >= 2) {
        const uint16_t gpe0EnPort = static_cast<uint16_t>(gpe0 + (gpeLen / 2U));
        const uint8_t curGpeEn0 = ioIn8(gpe0EnPort);
        // Arm GPE 0x4 (EC0_ / LID0 wake) and clear residual EC status from lps0Enter()
        ioOut8(gpe0EnPort, static_cast<uint8_t>(curGpeEn0 | (1U << 4)));
        clearAllGpe0Status(gpe0, gpeLen);
    }

    uint32_t irrSnap[7] {};
    readIrrSnapshot(irrSnap);

    const uint32_t enterResp = pmcSendOsHint(1U);

    WakeStatus wake {};
    uint32_t iters = 0;
    IdleEscalationState esc(gCfg.mode, gMwaitIbe);
    const uint32_t sleepStartTmr = ioIn32(pmTmr) & kPmTmrMask24;

    while (true) {
        const uint16_t curPm1 = (pm1Evt != 0) ? ioIn16(pm1Evt) : 0;
        const uint32_t curGpe = readGpePending(gpe0, gpeLen);
        uint32_t curIrr[7] {};
        readIrrSnapshot(curIrr);
        const uint32_t irrDelta = computeIrrDelta(curIrr, irrSnap);

        wake = evaluateWakeStatus(curPm1, curGpe, irrDelta);
        if (wake.shouldWake) {
            break;
        }

        const uint32_t t0 = ioIn32(pmTmr) & kPmTmrMask24;

        if (esc.mode == IdleMode::Mwait && gMwaitIbe) {
            doMonitor(const_cast<const uint32_t *>(&gMwaitLine));
            doMwait(0x00U, 0x01U); // Break on interrupt even with IF=0
        } else if (esc.mode == IdleMode::C2) {
            (void)ioIn8(static_cast<uint16_t>(gCStateBase + 1U));
            (void)ioIn32(pmTmr);
        } else {
            (void)ioIn8(static_cast<uint16_t>(gCStateBase + 2U));
            (void)ioIn32(pmTmr);
        }

        const uint32_t t1 = ioIn32(pmTmr) & kPmTmrMask24;
        const uint32_t dtTicks = (t1 - t0) & kPmTmrMask24;
        iters++;

        if (!esc.recordIteration(dtTicks)) {
            if (gCfg.debug) {
                kprintf("AMDS0ix: aborting stuck rapid-spin (spins=%u mode=%u irr0=0x%08x irr1=0x%08x)\n",
                        esc.fastSpins, static_cast<unsigned>(esc.mode), irrSnap[0], irrSnap[1]);
            }
            break;
        }

        if (iters > 10000000U) {
            break;
        }
    }

    const uint32_t exitResp = pmcSendOsHint(0U);
    const uint32_t totalPmTmrTicks = ((ioIn32(pmTmr) & kPmTmrMask24) - sleepStartTmr) & kPmTmrMask24;

    // Preserve PWRBTN_EN if a PM1 wake event latched so AppleACPIEventController
    // systemDidWakePhase1() sees it cleanly; otherwise restore saved PM1_EN.
    if (pm1EnPort != 0 && wake.pm1Wake == 0) {
        ioOut16(pm1EnPort, savedPm1En);
    }

    if (gCfg.debug) {
        kprintf("AMDS0ix: wake iters=%u tmr=%u pm1=0x%04x gpe=0x%08x irr=0x%08x pmc=(%u,%u) spinAbort=%d\n",
                iters, totalPmTmrTicks, wake.pm1Wake, wake.gpeWake, wake.irrWake,
                enterResp, exitResp, esc.abortedSpin ? 1 : 0);
    }
}

static uint32_t hookGetSystemStateForSleepType(void *self, uint32_t sleepType) {
    const uint32_t state = FunctionCast(hookGetSystemStateForSleepType, orgGetSystemStateForSleepType)(self, sleepType);
    const uint32_t mapped = remapAcpiSleepState(sleepType, state);
    if (mapped != state && gCfg.debug) {
        SYSLOG("amds0ix", "getSystemStateForSleepType(%u): S%u -> S%u (s2idle)",
               sleepType, state, mapped);
    }
    return mapped;
}

static void hookSleepPlatform(void *self) {
    if (__atomic_load_n(&gHwReady, __ATOMIC_ACQUIRE) != 2) {
        initHardwareOnce();
    }

    lps0Enter();
    __atomic_store_n(&gInS0ix, true, __ATOMIC_RELEASE);

    FunctionCast(hookSleepPlatform, orgSleepPlatform)(self);

    __atomic_store_n(&gInS0ix, false, __ATOMIC_RELEASE);
    lps0Exit();
}

// -----------------------------------------------------------------------------
// Config Parsing & Lilu Entry Points
// -----------------------------------------------------------------------------

static void parseBootArgs() {
    uint32_t dbg = 0;
    if (PE_parse_boot_argn("amds0ixdbg", &dbg, sizeof(dbg)) && dbg != 0) {
        gCfg.debug = true;
    } else if (checkKernelArgument("-amds0ixdbg") || checkKernelArgument("amds0ixdbg")) {
        gCfg.debug = true;
    }

    uint32_t tmp = 0;
    if (PE_parse_boot_argn("amds0ix_nolps0", &tmp, sizeof(tmp))) {
        gCfg.noLps0 = (tmp != 0);
    } else if (checkKernelArgument("amds0ix_nolps0")) {
        gCfg.noLps0 = true;
    }

    if (PE_parse_boot_argn("amds0ix_nopmc", &tmp, sizeof(tmp))) {
        gCfg.noPmc = (tmp != 0);
    } else if (checkKernelArgument("amds0ix_nopmc")) {
        gCfg.noPmc = true;
    }

    if (PE_parse_boot_argn("amds0ix_ec_wake", &tmp, sizeof(tmp))) {
        gCfg.ecWake = (tmp != 0);
    }
    if (PE_parse_boot_argn("amds0ix_cstate_port", &tmp, sizeof(tmp)) && tmp > 0 && tmp < 0x10000U) {
        gCfg.overrideCStatePort = static_cast<uint16_t>(tmp);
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

static void onPatcherLoad(void * /*user*/, KernelPatcher &patcher) {
    KernelPatcher::RouteRequest req("_pmCPUHalt", hookPmCPUHalt, orgPmCPUHalt);
    if (!patcher.routeMultiple(KernelPatcher::KernelID, &req, 1)) {
        SYSLOG("amds0ix", "failed to route _pmCPUHalt (%d)", patcher.getError());
        patcher.clearError();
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
        SYSLOG("amds0ix", "FADT sci=%u pm1a=0x%x tmr=0x%x gpe0=0x%x",
               gFadt->sciInterrupt, gFadt->pm1aEventBlock,
               gFadt->pmTimerBlock, gFadt->gpe0Block);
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

    gInitCall = thread_call_allocate(deferredInitCallback, nullptr);
    if (gInitCall != nullptr) {
        uint64_t deadline = 0;
        clock_interval_to_deadline(5000, kMillisecondScale, &deadline);
        thread_call_enter_delayed(gInitCall, deadline);
    }
}

} // namespace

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
