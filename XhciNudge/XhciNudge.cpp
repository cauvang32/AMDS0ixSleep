/*
 * XhciNudge.cpp - Sleep/Wake-safe AMD xHCI MSI interrupt nudge kext for macOS
 *
 * Reconstructed from local.XhciNudge with synchronous IOPMrootDomain priority
 * power-interest handling (registerPrioritySleepWakeInterest) so the 1 ms
 * LAPIC IPI nudge pauses synchronously during S0ix sleep and re-scans after wake.
 */

#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOService.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <libkern/OSAtomic.h>

extern "C" {
#include <kern/clock.h>
#include <kern/thread_call.h>
}

#include "XhciNudgeCore.hpp"

namespace {

constexpr uint32_t kMaxControllers   = 8;
constexpr uint32_t kMaxTargets       = 8;
constexpr uint32_t kLapicPhysBase    = XhciNudgeCore::kLapicPhysBase;
constexpr uint32_t kLapicMapSize     = 0x1000U;
constexpr uint32_t kMsrApicBase      = 0x0000001BU;
constexpr uint32_t kMsrX2ApicIcr     = 0x00000830U;
constexpr uint32_t kApicBaseX2Apic   = (1U << 10);
constexpr uint32_t kLapicIcrLow      = 0x300U;
constexpr uint32_t kLapicIcrHigh     = 0x310U;
constexpr uint32_t kLapicDeliveryBsy = (1U << 12);
constexpr uint32_t kIpiEdgeAssert    = (1U << 14);
constexpr uint32_t kPciClassXhciMask = 0xFFFFFF00U;
constexpr uint32_t kPciClassXhci     = 0x0C033000U;

struct XhciController {
    IOPCIDevice *dev;
    IOMemoryMap *bar0Map;
    volatile uint8_t *opRegsVa;
    uint8_t msiCapOff;
    uint8_t pmCapOff;
};

struct NudgeTarget {
    uint8_t vector;
    uint8_t apicId;
};

static uint32_t gIntervalMs    = 1;
static uint32_t gTicksPerCheck = 1000;
static bool     gX2apic        = false;

static IOMemoryMap      *gLapicMap = nullptr;
static volatile uint8_t *gLapicVa  = nullptr;
static thread_call_t     gCall     = nullptr;

static uint32_t       gCtlCount = 0;
static XhciController gCtl[kMaxControllers] {};

static uint32_t    gTargetCount = 0;
static NudgeTarget gTarget[kMaxTargets] {};

static XhciNudgeCore::WakeRescanState gWakeState {};
static volatile uint8_t               gFastRescanReq = 0;
static volatile bool                  gSleeping      = false;
static volatile bool                  gTerminated    = false;

static inline uint64_t rdmsr64(uint32_t msr) {
    uint32_t lo = 0, hi = 0;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return (static_cast<uint64_t>(hi) << 32) | lo;
}

static inline void wrmsr64(uint32_t msr, uint64_t val) {
    uint32_t lo = static_cast<uint32_t>(val & 0xFFFFFFFFU);
    uint32_t hi = static_cast<uint32_t>(val >> 32);
    __asm__ volatile("wrmsr" :: "a"(lo), "d"(hi), "c"(msr));
}

static inline uint64_t saveAndDisableIrqs() {
    uint64_t flags = 0;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags) :: "memory");
    return flags;
}

static inline void restoreIrqs(uint64_t flags) {
    if (flags & 0x200ULL) {
        __asm__ volatile("sti" ::: "memory");
    }
}

static void sendFixedIpi(uint8_t vector, uint8_t apicId) {
    const uint64_t flags = saveAndDisableIrqs();
    if (gX2apic) {
        const uint64_t icr = (static_cast<uint64_t>(apicId) << 32) |
                             static_cast<uint64_t>(vector | kIpiEdgeAssert);
        wrmsr64(kMsrX2ApicIcr, icr);
    } else if (gLapicVa != nullptr) {
        volatile uint32_t *icrLow =
            reinterpret_cast<volatile uint32_t *>(gLapicVa + kLapicIcrLow);
        volatile uint32_t *icrHigh =
            reinterpret_cast<volatile uint32_t *>(gLapicVa + kLapicIcrHigh);
        while ((*icrLow & kLapicDeliveryBsy) != 0) {
            __asm__ volatile("pause" ::: "memory");
        }
        *icrHigh = static_cast<uint32_t>(apicId) << 24;
        *icrLow  = static_cast<uint32_t>(vector) | kIpiEdgeAssert;
    }
    restoreIrqs(flags);
}

static void scheduleNextTick(uint32_t delayMs) {
    if (__atomic_load_n(&gSleeping, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&gTerminated, __ATOMIC_ACQUIRE) ||
        gCall == nullptr) {
        return;
    }
    uint64_t deadline = 0;
    clock_interval_to_deadline(delayMs, kMillisecondScale, &deadline);
    thread_call_enter_delayed(gCall, deadline);
}

static void releaseControllers() {
    for (uint32_t i = 0; i < gCtlCount && i < kMaxControllers; ++i) {
        if (gCtl[i].bar0Map != nullptr) {
            gCtl[i].bar0Map->release();
            gCtl[i].bar0Map  = nullptr;
            gCtl[i].opRegsVa = nullptr;
        }
        if (gCtl[i].dev != nullptr) {
            gCtl[i].dev->release();
            gCtl[i].dev = nullptr;
        }
        gCtl[i].msiCapOff = 0;
        gCtl[i].pmCapOff  = 0;
    }
    gCtlCount = 0;
}

static void scanControllers() {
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
        if (gCtlCount >= kMaxControllers) {
            break;
        }
        IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, obj);
        if (pci == nullptr) {
            continue;
        }

        bool alreadyTracked = false;
        for (uint32_t i = 0; i < gCtlCount; ++i) {
            if (gCtl[i].dev == pci) {
                alreadyTracked = true;
                break;
            }
        }
        if (alreadyTracked) {
            continue;
        }

        const uint32_t classRev = pci->extendedConfigRead32(0x08);
        if ((classRev & kPciClassXhciMask) != kPciClassXhci) {
            continue;
        }

        XhciController &slot = gCtl[gCtlCount];
        bzero(&slot, sizeof(slot));
        pci->retain();
        slot.dev = pci;

        IOByteCount capOff = 0;
        if (pci->extendedFindPCICapability(0x05, &capOff) != 0) {
            slot.msiCapOff = static_cast<uint8_t>(capOff);
        }
        capOff = 0;
        if (pci->extendedFindPCICapability(0x01, &capOff) != 0) {
            slot.pmCapOff = static_cast<uint8_t>(capOff);
        }

        IOMemoryMap *map = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
        if (map != nullptr) {
            slot.bar0Map = map;
            uint8_t *capBase = reinterpret_cast<uint8_t *>(map->getVirtualAddress());
            const uint8_t rawCapLen = (map->getLength() >= 1U)
                ? *reinterpret_cast<const volatile uint8_t *>(capBase)
                : 0U;
            const uint8_t opOff = XhciNudgeCore::parseOpRegsOffset(rawCapLen, map->getLength());
            if (opOff != 0U) {
                slot.opRegsVa = capBase + opOff;
            }
        }
        gCtlCount++;
    }
    iter->release();
}

static void refreshTargets() {
    uint32_t found = 0;
    for (uint32_t i = 0; i < gCtlCount && i < kMaxControllers; ++i) {
        XhciController &c = gCtl[i];
        if (c.dev == nullptr || c.msiCapOff == 0 || c.opRegsVa == nullptr) {
            continue;
        }

        const uint16_t vendorId = c.dev->extendedConfigRead16(0x00);
        const bool hasPmCap = (c.pmCapOff != 0);
        const uint16_t pmcsr = hasPmCap ? c.dev->extendedConfigRead16(c.pmCapOff + 4) : 0U;
        const uint16_t cmd = c.dev->extendedConfigRead16(0x04);
        const uint16_t msiCtrl = c.dev->extendedConfigRead16(c.msiCapOff + 2);
        const uint32_t usbsts = *reinterpret_cast<volatile uint32_t *>(c.opRegsVa + 4U);

        if (!XhciNudgeCore::isXhciRunning(vendorId, pmcsr, hasPmCap, cmd, msiCtrl, usbsts)) {
            continue;
        }

        const uint32_t msgAddr = c.dev->extendedConfigRead32(c.msiCapOff + 4);
        const uint8_t  is64    = (msiCtrl >> 7) & 0x1U;
        const uint32_t dataOff = c.msiCapOff + 8U + (is64 * 4U);
        const uint16_t msgData = c.dev->extendedConfigRead16(dataOff);

        uint8_t vector = 0;
        uint8_t apicId = 0;
        if (!XhciNudgeCore::decodeMsiTarget(msgAddr, msgData, &vector, &apicId)) {
            continue;
        }

        if (found < kMaxTargets) {
            const bool changed = (gTarget[found].vector != vector) ||
                                 (gTarget[found].apicId != apicId) ||
                                 (found >= gTargetCount);
            if (changed) {
                IOLog("XhciNudge: %s vector 0x%02x -> APIC %u\n",
                      c.dev->getName(), vector, apicId);
            }
            gTarget[found].vector = vector;
            gTarget[found].apicId = apicId;
            found++;
        }
    }
    gTargetCount = found;
}

static void tick(thread_call_param_t /*param0*/, thread_call_param_t /*param1*/) {
    if (__atomic_load_n(&gSleeping, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&gTerminated, __ATOMIC_ACQUIRE)) {
        return;
    }

    if (__atomic_exchange_n(&gFastRescanReq, 0, __ATOMIC_ACQ_REL) != 0) {
        (void)gWakeState.onHasPoweredOn();
    }

    if (gWakeState.shouldRescan(gTicksPerCheck)) {
        if (gCtlCount < kMaxControllers) {
            scanControllers();
        }
        refreshTargets();
    }

    const uint32_t count = gTargetCount;
    for (uint32_t i = 0; i < count && i < kMaxTargets; ++i) {
        sendFixedIpi(gTarget[i].vector, gTarget[i].apicId);
    }

    scheduleNextTick(gIntervalMs);
}

} // namespace

class XhciNudge : public IOService {
    OSDeclareDefaultStructors(XhciNudge);

public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;

private:
    IONotifier *fPowerNotifier = nullptr;
    static IOReturn powerEventHandler(void *target,
                                      void *refCon,
                                      UInt32 messageType,
                                      IOService *provider,
                                      void *messageArgument,
                                      vm_size_t argSize);
};

#define super IOService
OSDefineMetaClassAndStructors(XhciNudge, IOService);

// Synchronous priority sleep/wake handler: must NEVER dereference messageArgument
// as IOPowerStateChangeNotification* (verified against AirPort_RTW89::powerEvent
// and XNU _registerPrioritySleepWakeInterest).
IOReturn XhciNudge::powerEventHandler(void * /*target*/,
                                      void * /*refCon*/,
                                      UInt32 messageType,
                                      IOService * /*provider*/,
                                      void * /*messageArgument*/,
                                      vm_size_t /*argSize*/) {
    switch (messageType) {
        case kIOMessageSystemWillSleep:
        case kIOMessageSystemWillPowerOff:
        case kIOMessageSystemWillRestart:
            __atomic_store_n(&gSleeping, true, __ATOMIC_RELEASE);
            if (gCall != nullptr) {
                thread_call_cancel_wait(gCall);
            }
            gWakeState.onWillSleep();
            IOLog("XhciNudge: paused for power transition (0x%08x)\n",
                  static_cast<unsigned int>(messageType));
            return kIOReturnSuccess;

        case kIOMessageSystemWillPowerOn:
            // Resume early with 25 ms rapid rescan so xHCI D3->D0 resume doesn't miss MSIs
            if (__atomic_exchange_n(&gSleeping, false, __ATOMIC_ACQ_REL)) {
                (void)gWakeState.onWillPowerOn();
                gTargetCount = 0;
                scheduleNextTick(10);
                IOLog("XhciNudge: early wake resume (WillPowerOn, 25 ms rapid rescan)\n");
            }
            return kIOReturnSuccess;

        case kIOMessageSystemHasPoweredOn:
            if (__atomic_exchange_n(&gSleeping, false, __ATOMIC_ACQ_REL)) {
                (void)gWakeState.onHasPoweredOn();
                gTargetCount = 0;
                scheduleNextTick(10);
                IOLog("XhciNudge: resumed on HasPoweredOn\n");
            } else {
                __atomic_store_n(&gFastRescanReq, 1, __ATOMIC_RELEASE);
            }
            return kIOReturnSuccess;

        case kIOMessageSystemWillNotSleep:
            if (__atomic_exchange_n(&gSleeping, false, __ATOMIC_ACQ_REL)) {
                gWakeState.onWillNotSleep();
                scheduleNextTick(gIntervalMs);
            }
            return kIOReturnSuccess;

        default:
            return kIOReturnSuccess;
    }
}

bool XhciNudge::start(IOService *provider) {
    if (!super::start(provider)) {
        return false;
    }

    uint32_t argMs = gIntervalMs;
    if (PE_parse_boot_argn("xhcinudge", &argMs, sizeof(argMs))) {
        gIntervalMs = argMs;
    }

    if (gIntervalMs == 0) {
        IOLog("XhciNudge: disabled by boot-arg xhcinudge=0\n");
        return false;
    }

    gTicksPerCheck = (gIntervalMs <= 1000U) ? (1000U / gIntervalMs) : 1U;
    if (gTicksPerCheck == 0) {
        gTicksPerCheck = 1U;
    }

    const uint64_t apicBase = rdmsr64(kMsrApicBase);
    gX2apic = ((apicBase & kApicBaseX2Apic) != 0);

    if (!gX2apic) {
        IOMemoryDescriptor *desc = IOMemoryDescriptor::withPhysicalAddress(
            static_cast<IOPhysicalAddress>(kLapicPhysBase),
            kLapicMapSize,
            kIODirectionInOut);
        if (desc == nullptr) {
            IOLog("XhciNudge: cannot map the local APIC, disabled\n");
            return false;
        }
        gLapicMap = desc->map(kIOMapInhibitCache);
        desc->release();
        if (gLapicMap == nullptr) {
            IOLog("XhciNudge: cannot map the local APIC, disabled\n");
            return false;
        }
        gLapicVa = reinterpret_cast<volatile uint8_t *>(gLapicMap->getVirtualAddress());
    }

    __atomic_store_n(&gSleeping, false, __ATOMIC_RELEASE);
    __atomic_store_n(&gTerminated, false, __ATOMIC_RELEASE);

    gCall = thread_call_allocate(tick, nullptr);
    if (gCall == nullptr) {
        IOLog("XhciNudge: thread_call_allocate failed, disabled\n");
        stop(provider);
        return false;
    }

    fPowerNotifier = registerPrioritySleepWakeInterest(powerEventHandler, this, nullptr);
    if (fPowerNotifier == nullptr) {
        IOLog("XhciNudge: warning - could not register sleep/wake notifier\n");
    }

    IOLog("XhciNudge: 1.3.0 (sleep-aware + WillPowerOn rapid rescan) nudging XHCI controllers every %u ms (%s)\n",
          gIntervalMs, gX2apic ? "x2apic" : "xapic");

    thread_call_enter(gCall);
    registerService();
    return true;
}

void XhciNudge::stop(IOService *provider) {
    __atomic_store_n(&gTerminated, true, __ATOMIC_RELEASE);
    __atomic_store_n(&gSleeping, true, __ATOMIC_RELEASE);

    if (fPowerNotifier != nullptr) {
        fPowerNotifier->remove();
        fPowerNotifier = nullptr;
    }

    if (gCall != nullptr) {
        thread_call_cancel_wait(gCall);
        thread_call_free(gCall);
        gCall = nullptr;
    }

    releaseControllers();

    if (gLapicMap != nullptr) {
        gLapicMap->release();
        gLapicMap = nullptr;
        gLapicVa  = nullptr;
    }

    super::stop(provider);
}

void XhciNudge::free() {
    super::free();
}
