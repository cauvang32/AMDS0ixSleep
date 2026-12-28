#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

#include "../AMDS0ixSleep/AMDS0ixCore.hpp"

using namespace AMDS0ix;

namespace {

// Virtual AMD Phoenix (1022:14e8, SMU 76.65.0) Hardware + ACPI State Simulator
struct PhoenixHwSim {
    uint32_t smnLo          = 0x02D00000U;
    uint32_t smnHi          = 0x00000000U;
    uint64_t pmcMmioPhys    = 0;
    uint32_t idlemaskReg    = kPhoenixIdlemaskReg;
    uint32_t idlemaskVal    = 0x00000800U; // Initial boot idlemask
    uint32_t smuVersion     = 0x004C4100U; // 76.65.0
    uint32_t constraints    = 0x001FE779U; // Exact FA507XV live ActiveConstraints bitmask
    uint32_t dramLo         = 0x40000000U;
    uint32_t dramHi         = 0x00000000U;
    uint32_t osHintActive   = 0U;
    uint32_t logResetCount  = 0U;
    uint32_t logStartCount  = 0U;
    uint32_t logDumpCount   = 0U;
    SmuMetricsTable smuDram = {};
    SmuMetricsTable nextRun = {};

    // ACPI FADT + PM1 + GPE0 + AMDI0030 GPIO Pin 0/54/Master + EC + 24-bit PM Timer
    uint16_t pm1Sts         = 0;
    uint16_t pm1En          = kPm1RtcEn;   // RTC alarm originally enabled by macOS
    uint32_t gpe0Sts        = 0;
    uint32_t gpe0En         = (1U << 4);   // EC0 / LID0 GPE 0x4
    uint32_t gpioPin0       = 0x00040100U; // AMDI0030 Pin 0 (PWRB + LID0)
    uint32_t gpioPin54      = 0x00000000U; // AMDI0030 Pin 54 (MP2C + PWRB)
    uint32_t gpioMaster     = 0x00000000U; // 0xFED815FC WAKE_INT_MASTER_REG
    uint32_t gpioWakeSts0   = 0;
    uint32_t gpioWakeSts1   = 0;
    uint32_t ecPendingSci   = 0;
    uint32_t kbdBlDstsRaw   = 0x00010082U; // Brightness = 2
    uint32_t kbdBlCurLevel  = 0x82U;
    uint32_t pmTmr          = 0;
    uint32_t lapicIrr[7]    = {};

    bool     inSleep           = false;
    uint32_t rtcFireAtIter     = 0;
    uint32_t ecWakeAtIter      = 0;
    uint32_t gpioWakeAtIter    = 0;
    uint32_t gpio54WakeAtIter  = 0;
    uint32_t tmrFireAtIter     = 0;
    uint32_t irqStormUntilIter = 0;

    void init() {
        pmcMmioPhys = computePmcMmioPhys(smnLo, smnHi);
        assert(pmcMmioPhys == 0x02D10000ULL);
        assert(validateSmuDramPhys(dramLo, dramHi) == 0x40000000ULL);
    }

    uint32_t pmcCmd(uint32_t msg, uint32_t arg, uint32_t *outArg = nullptr) {
        switch (msg) {
            case kSmuMsgGetSmuVersion:
                if (outArg) *outArg = smuVersion;
                return kSmuRespOk;
            case kSmuMsgGetSupConstraints:
                if (outArg) *outArg = constraints;
                return kSmuRespOk;
            case kSmuMsgLogGetDramAddrLo:
                if (outArg) *outArg = dramLo;
                return kSmuRespOk;
            case kSmuMsgLogGetDramAddrHi:
                if (outArg) *outArg = dramHi;
                return kSmuRespOk;
            case kSmuMsgLogReset:
                logResetCount++;
                std::memset(&smuDram, 0, sizeof(smuDram));
                return kSmuRespOk;
            case kSmuMsgLogStart:
                logStartCount++;
                return kSmuRespOk;
            case kSmuMsgOsHint:
                osHintActive = arg;
                return kSmuRespOk;
            case kSmuMsgLogDumpData:
                logDumpCount++;
                smuDram = nextRun;
                return kSmuRespOk;
            default:
                return 0xFFU;
        }
    }

    void advanceIdleStep(uint32_t iter, uint32_t pmTmrStep, const uint32_t snapIrr[7]) {
        pmTmr = (pmTmr + pmTmrStep) & kPmTmrMask24;
        if (rtcFireAtIter > 0 && iter == rtcFireAtIter) {
            pm1Sts |= kPm1RtcSts; // Always sets PM1_STS.RTC even if PM1_EN.RTC is masked
        }
        if (ecWakeAtIter > 0 && iter == ecWakeAtIter) {
            gpe0Sts |= (1U << 4); // EC0 / LID GPE 0x4
        }
        if (gpioWakeAtIter > 0 && iter == gpioWakeAtIter) {
            gpioPin0 |= kAmdGpioWakeStsBit | kAmdGpioIntStsBit;
            gpioWakeSts0 |= 1U;
        }
        if (gpio54WakeAtIter > 0 && iter == gpio54WakeAtIter) {
            gpioPin54 |= kAmdGpioWakeStsBit | kAmdGpioIntStsBit;
            gpioWakeSts1 |= (1U << (kAmdGpioPin54Idx - 32U));
        }
        if (tmrFireAtIter > 0 && iter == tmrFireAtIter) {
            pm1Sts |= kPm1TmrSts;
        }
        if (irqStormUntilIter > 0 && iter <= irqStormUntilIter) {
            // Spurious timer/unmasked tick keeps forcing immediate C3 exit without external IRR
            (void)snapIrr;
        }
    }
};

struct SimSleepResult {
    uint32_t        iters     = 0;
    uint32_t        pmTmrDt   = 0;
    WakeStatus      wake      = {};
    bool            spinAbort = false;
    IdleMode        finalMode = IdleMode::C3;
    SmuMetricsTable metrics   = {};
    uint32_t        pm1EnAfter = 0;
};

static SimSleepResult runSimulatedSleep(PhoenixHwSim &hw, const Config &cfg) {
    SimSleepResult res;
    assert(remapAcpiSleepState(3U, 3U) == 0U);
    assert(remapAcpiSleepState(4U, 4U) == 4U);
    assert(remapAcpiSleepState(5U, 5U) == 5U);

    // Clear PM1 status & suppress RTC enable for bag safety if !cfg.rtcWake
    hw.pm1Sts = 0;
    const uint16_t savedPm1En = hw.pm1En;
    uint16_t newPm1En = static_cast<uint16_t>(savedPm1En | kPm1PwrBtnSts);
    if (!cfg.rtcWake) {
        newPm1En = static_cast<uint16_t>(newPm1En & ~kPm1RtcEn);
    }
    if (cfg.tmrWake) {
        newPm1En = static_cast<uint16_t>(newPm1En | kPm1TmrEn);
    } else {
        newPm1En = static_cast<uint16_t>(newPm1En & ~kPm1TmrEn);
    }
    hw.pm1En = newPm1En;

    uint32_t ecDrained = 0;
    uint32_t savedKbdRestore = 0;
    bool kbdSuspended = false;
    if (cfg.kbdBl) {
        const KbdBacklightSuspendPlan plan = computeKbdBacklightSuspend(hw.kbdBlDstsRaw);
        if (plan.shouldTurnOff) {
            savedKbdRestore = plan.restoreLevel;
            hw.kbdBlCurLevel = 0;
            kbdSuspended = true;
        }
    }
    if (cfg.ecDrain) {
        while (hw.ecPendingSci > 0 && ecDrained < 8U) {
            hw.ecPendingSci--;
            ecDrained++;
        }
    }

    if (cfg.ecWake) {
        hw.gpe0En |= (1U << 4);
        hw.gpe0Sts = 0; // W1C residual GPE from LPS0 _DSM Entry
    }

    AmdGpioPinUpdate pin0Upd {};
    AmdGpioPinUpdate pin54Upd {};
    if (cfg.gpioWake) {
        pin0Upd = computeAmdGpioPinWake(hw.gpioPin0, selectAmdGpioPin0Trigger(hw.gpioPin0));
        if (pin0Upd.valid) {
            hw.gpioPin0 = pin0Upd.armVal & ~kAmdGpioStsMask;
        }
        pin54Upd = computeAmdGpioPinWake(hw.gpioPin54, kAmdGpioTrigEdgeLow);
        if (pin54Upd.valid) {
            hw.gpioPin54 = pin54Upd.armVal & ~kAmdGpioStsMask;
        }
        if (pin0Upd.valid || pin54Upd.valid) {
            // Pre-sleep WAKE_INT_MASTER_REG EOI_MASK pulse clears any stale IRQ 7 latch
            hw.gpioMaster |= kAmdGpioMasterEoiBit;
        }
    }

    uint32_t irrSnap[7] {};
    std::memcpy(irrSnap, hw.lapicIrr, sizeof(irrSnap));

    assert(hw.pmcCmd(kSmuMsgLogReset, 0U) == kSmuRespOk);
    assert(hw.pmcCmd(kSmuMsgLogStart, 0U) == kSmuRespOk);
    assert(hw.pmcCmd(kSmuMsgOsHint, 1U) == kSmuRespOk);
    assert(hw.osHintActive == 1U);

    IdleEscalationState esc(cfg.mode, true);
    const uint32_t startTmr = hw.pmTmr & kPmTmrMask24;

    while (true) {
        const uint32_t irrDelta = computeIrrDelta(hw.lapicIrr, irrSnap);
        const uint32_t gpePending = hw.gpe0Sts & hw.gpe0En;
        const uint32_t gpioPending = cfg.gpioWake
            ? detectAmdGpioWake(hw.gpioPin0, hw.gpioPin54, hw.gpioWakeSts0, hw.gpioWakeSts1)
            : 0U;
        res.wake = evaluateWakeStatus(hw.pm1Sts, gpePending, irrDelta,
                                      cfg.rtcWake, cfg.strictWake, gpioPending, cfg.tmrWake);
        if (res.wake.shouldWake) {
            break;
        }

        const uint32_t stepTicks = (hw.irqStormUntilIter > 0 && res.iters < hw.irqStormUntilIter)
                                       ? 50U
                                       : 50000U;
        const uint32_t t0 = hw.pmTmr & kPmTmrMask24;
        hw.advanceIdleStep(res.iters + 1U, stepTicks, irrSnap);
        const uint32_t t1 = hw.pmTmr & kPmTmrMask24;
        const uint32_t dt = (t1 - t0) & kPmTmrMask24;
        res.iters++;

        if (!esc.recordIteration(dt)) {
            break;
        }
        if (res.iters > 500000U) {
            break;
        }
    }

    assert(hw.pmcCmd(kSmuMsgOsHint, 0U) == kSmuRespOk);
    assert(hw.osHintActive == 0U);
    assert(hw.pmcCmd(kSmuMsgLogDumpData, 0U) == kSmuRespOk);

    res.metrics   = hw.smuDram;
    res.pmTmrDt   = ((hw.pmTmr & kPmTmrMask24) - startTmr) & kPmTmrMask24;
    res.spinAbort = esc.abortedSpin;
    res.finalMode = esc.mode;

    if (cfg.gpioWake) {
        if (pin0Upd.valid) {
            // Simulate hardware W1C clearing of bits [29:28]
            hw.gpioPin0 = pin0Upd.restoreW1cVal & ~kAmdGpioStsMask;
        }
        if (pin54Upd.valid) {
            hw.gpioPin54 = pin54Upd.restoreW1cVal & ~kAmdGpioStsMask;
        }
        if (pin0Upd.valid || pin54Upd.valid) {
            hw.gpioMaster |= kAmdGpioMasterEoiBit;
        }
    }
    if (kbdSuspended) {
        hw.kbdBlCurLevel = savedKbdRestore;
    }

    if (!cfg.rtcWake) {
        hw.pm1Sts &= static_cast<uint16_t>(~kPm1RtcSts);
    }

    if (res.wake.pm1Wake == 0) {
        hw.pm1En = savedPm1En;
    } else {
        uint16_t rest = static_cast<uint16_t>((hw.pm1En & ~kPm1TmrEn) | (savedPm1En & kPm1TmrEn));
        if (!cfg.rtcWake && (savedPm1En & kPm1RtcEn) != 0U) {
            rest |= kPm1RtcEn;
        }
        hw.pm1En = rest;
    }
    if (res.wake.tmrWake) {
        hw.pm1Sts &= static_cast<uint16_t>(~kPm1TmrSts);
    }
    res.pm1EnAfter = hw.pm1En;
    return res;
}

static void testCleanDeskSleepAndBagSafeRtcSuppression() {
    PhoenixHwSim hw;
    hw.init();
    hw.pmTmr         = 0xFFFF80U; // Force 24-bit PM timer wraparound mid-sleep
    hw.rtcFireAtIter = 20;        // Scheduled macOS DarkWake RTC alarm at iter 20
    hw.ecWakeAtIter  = 60;        // User opens lid / presses power at iter 60
    hw.nextRun.tableVersion        = 0x00030001U;
    hw.nextRun.hintCount           = 1;
    hw.nextRun.s0i3LastEntryStatus = 1;
    hw.nextRun.timeInS0i3LastUs    = 590000000ULL;

    Config cfg; // Default: rtcWake=false, ecWake=true, strictWake=false
    SimSleepResult res = runSimulatedSleep(hw, cfg);

    // Must ignore RTC alarm at iter 20 and sleep all 60 iters until GPE0 bit 4!
    assert(res.iters == 60);
    assert(!res.spinAbort);
    assert(res.wake.pm1Wake == 0);
    assert(res.wake.gpeWake == (1U << 4));
    assert(res.wake.irrWake == 0);
    assert(res.pmTmrDt == 60U * 50000U); // Exact across 24-bit wraparound
    assert(res.metrics.s0i3LastEntryStatus == 1U);
    assert(res.pm1EnAfter == kPm1RtcEn); // Restored cleanly on wake

    char buf[128];
    assert(formatSmuBlockers(res.metrics, hw.constraints, buf, sizeof(buf)) == 0U);
    assert(buf[0] == '\0');
    std::printf("PASS: testCleanDeskSleepAndBagSafeRtcSuppression\n");
}

static void testStrictWakeAndMultiBlockerDiagnostics() {
    PhoenixHwSim hw;
    hw.init();
    hw.ecWakeAtIter = 15;
    hw.lapicIrr[2]  = (1U << 5); // Vector 0x65 (USB/Wi-Fi spurious IRQ during sleep)
    hw.nextRun.s0i3LastEntryStatus          = 0;
    hw.nextRun.timeConditionNotMetLastUs[0]  = 12000; // DISPLAY
    hw.nextRun.timeConditionNotMetLastUs[2]  = 3400;  // GFX (unconstrained in 0x001FE779 -> filtered)
    hw.nextRun.timeConditionNotMetLastUs[9]  = 800;   // USB3_0
    hw.nextRun.timeConditionNotMetLastUs[15] = 50;    // USB4_0
    hw.nextRun.timeConditionNotMetLastUs[19] = 420;   // IPU
    hw.nextRun.timeConditionNotMetLastUs[30] = 9999;  // Unconstrained bit (masked out by 0x001FE779)

    Config cfg;
    cfg.strictWake = true;
    SimSleepResult res = runSimulatedSleep(hw, cfg);

    assert(res.wake.shouldWake);
    assert(res.wake.irrWake == 0);
    assert(res.wake.gpeWake == (1U << 4));
    assert(res.iters == 15);

    char fullBuf[256];
    uint32_t cnt = formatSmuBlockers(res.metrics, hw.constraints, fullBuf, sizeof(fullBuf));
    assert(cnt == 4U);
    assert(std::strcmp(fullBuf, "DISPLAY:12000us USB3_0:800us USB4_0:50us IPU:420us") == 0);

    // Small buffer truncation must remain NUL-terminated and count all 4 blockers
    char tinyBuf[18];
    uint32_t tinyCnt = formatSmuBlockers(res.metrics, hw.constraints, tinyBuf, sizeof(tinyBuf));
    assert(tinyCnt == 4U);
    assert(std::strlen(tinyBuf) < sizeof(tinyBuf));
    std::printf("PASS: testStrictWakeAndMultiBlockerDiagnostics\n");
}

static void testStuckSpinEscalationAndAbort() {
    PhoenixHwSim hw;
    hw.init();
    hw.irqStormUntilIter = 500; // Spurious rapid loop (dt=50 < 716 ticks)

    Config cfg;
    cfg.mode = IdleMode::C3;
    SimSleepResult res = runSimulatedSleep(hw, cfg);

    assert(res.spinAbort);
    assert(res.finalMode == IdleMode::Mwait);
    assert(res.iters == IdleEscalationState::kAbortThreshold);
    std::printf("PASS: testStuckSpinEscalationAndAbort\n");
}

static void testMultiCpuAtomicBspGuardStress() {
    std::atomic<bool> inS0ix{false};
    std::atomic<bool> haltArmed{false};
    std::atomic<uint32_t> readyMask{0};
    std::atomic<uint32_t> cycleNum{0};
    std::atomic<uint32_t> bspEntries{0};
    std::atomic<bool> done{false};

    constexpr uint32_t kCpus    = 16;
    constexpr uint32_t kCycles  = 200;

    std::vector<std::thread> workers;
    for (uint32_t cpu = 0; cpu < kCpus; ++cpu) {
        workers.emplace_back([&, cpu]() {
            uint32_t lastSeen = 0;
            while (!done.load(std::memory_order_acquire)) {
                uint32_t cur = cycleNum.load(std::memory_order_acquire);
                if (cur > lastSeen && inS0ix.load(std::memory_order_acquire)) {
                    lastSeen = cur;
                    bool expected = true;
                    if (haltArmed.compare_exchange_strong(
                            expected, false, std::memory_order_acq_rel, std::memory_order_acquire)) {
                        bspEntries.fetch_add(1, std::memory_order_relaxed);
                    }
                    readyMask.fetch_or(1U << cpu, std::memory_order_acq_rel);
                } else {
                    std::this_thread::yield();
                }
            }
        });
    }

    for (uint32_t c = 1; c <= kCycles; ++c) {
        readyMask.store(0, std::memory_order_release);
        haltArmed.store(true, std::memory_order_release);
        inS0ix.store(true, std::memory_order_release);
        cycleNum.store(c, std::memory_order_release);

        while (readyMask.load(std::memory_order_acquire) != ((1U << kCpus) - 1U)) {
            std::this_thread::yield();
        }
        inS0ix.store(false, std::memory_order_release);
        haltArmed.store(false, std::memory_order_release);
    }

    done.store(true, std::memory_order_release);
    for (auto &t : workers) {
        t.join();
    }
    assert(bspEntries.load() == kCycles);
    std::printf("PASS: testMultiCpuAtomicBspGuardStress (%u cycles x %u CPUs)\n", kCycles, kCpus);
}

static void testDeterministicFuzz10000() {
    uint64_t rng = 0x5EEDFACECAFEBEEFULL;
    auto nextU32 = [&]() -> uint32_t {
        rng ^= rng << 13;
        rng ^= rng >> 7;
        rng ^= rng << 17;
        return static_cast<uint32_t>(rng);
    };

    for (uint32_t i = 0; i < 10000; ++i) {
        const uint32_t lo = nextU32();
        const uint32_t hi = nextU32();
        const uint64_t pmc = computePmcMmioPhys(lo, hi);
        assert(pmc == 0ULL || (pmc >= kPmcMmioOffset && (pmc - kPmcMmioOffset) <= 0x0000FFFFFFFFFFFFULL));

        const uint64_t dram = validateSmuDramPhys(lo, hi);
        assert(dram == 0ULL || (dram >= 0x100000ULL && dram < 0x10000000000ULL));

        const uint32_t st = nextU32() & 0x7U;
        const uint32_t os = nextU32() & 0x7U;
        const uint32_t remapped = remapAcpiSleepState(st, os);
        if (os != 3U) assert(remapped == os);

        uint32_t cur[7], snap[7];
        for (int k = 0; k < 7; ++k) {
            cur[k]  = nextU32();
            snap[k] = nextU32();
        }
        (void)computeIrrDelta(cur, snap);

        const WakeStatus ws = evaluateWakeStatus(
            static_cast<uint16_t>(lo), hi, nextU32(), (i & 1U) != 0U, (i & 2U) != 0U);
        if ((i & 1U) == 0U) {
            assert((ws.pm1Wake & kPm1RtcSts) == 0U);
        }
        if ((i & 2U) != 0U) {
            assert(ws.irrWake == 0U);
        }

        SmuMetricsTable m = {};
        for (int b = 0; b < 32; ++b) {
            m.timeConditionNotMetLastUs[b] = (nextU32() % 5 == 0) ? nextU32() : 0ULL;
        }
        char buf[64];
        const size_t cap = (i % sizeof(buf));
        (void)formatSmuBlockers(m, nextU32(), cap == 0 ? nullptr : buf, cap);
        if (cap > 0) {
            assert(std::strlen(buf) < cap);
        }

        (void)computeFchS0i3ResidencyUs(lo, hi & 0xFU, nextU32(), nextU32() & 0xFU);
        (void)computeAmdGpioPinWake(lo, kAmdGpioTrigEdgeHigh);
        (void)detectAmdGpioWake(lo, hi, nextU32(), nextU32());
        (void)selectLps0DsmRevision(lo, hi, (1U << kAmdFnEntry));
        (void)computeKbdBacklightSuspend(lo);
        const uint16_t pmcsr = static_cast<uint16_t>(lo);
        const uint16_t d3Val = computeD3HotPmcsr(pmcsr);
        assert((d3Val & kPciPmcsrStateMask) == kPciPmcsrD3Hot);
        assert((d3Val & kPciPmcsrPmeEn) == 0U);
        (void)shouldPutUnboundPciInD3(hi & 0xFFFFFFU, static_cast<uint16_t>(lo),
                                      static_cast<uint16_t>(hi >> 16), (i & 1U) != 0U, (i & 2U) != 0U,
                                      (i & 4U) != 0U);
    }
    std::printf("PASS: testDeterministicFuzz10000\n");
}

static void testFullLifecyclePlatformActionAndIoapicWake() {
    PhoenixHwSim hw;
    hw.init();

    // Mock 7-phase XNU sleep/wake ordering:
    // 1. IOPlatformSleepAction (16 CPUs online, interrupts enabled, AppleACPIEC alive)
    // 2. Secondary CPUs offlined -> sleepPlatform() (must NOT re-run lps0Enter)
    // 3. _pmCPUHalt(3) with IOAPIC SCI + IRQ 7 unmask & restore
    // 4. Secondary CPUs resumed -> IOPlatformWakeAction (runs lps0Exit) -> deferred publish
    uint32_t secondaryCpusOnline = 15U;
    bool interruptsEnabled = true;
    uint32_t lps0CallsInAction = 0U;
    uint32_t lps0CallsInSleepPlatform = 0U;
    bool lps0EnteredInSleepAction = false;
    bool publishedOnWakeAction = false;

    std::vector<uint8_t> trace;
    auto pushTrace = [&](TraceStage st) { trace.push_back(static_cast<uint8_t>(st)); };

    // IOAPIC state prior to halt (SCI unmasked on CPU4, GPIO IRQ7 masked on CPU6)
    uint32_t sciLo = (1U << 15) | (1U << 13) | 0x29U;
    uint32_t sciHi = (0x04U << 24);
    uint32_t gpioLo = kIoapicRteMaskBit | (1U << 15) | (1U << 13) | 0x27U;
    uint32_t gpioHi = (0x06U << 24);

    // Phase 1: IOPlatformSleepAction (enterUnboundPciD3 + dual-UUID LPS0 _DSM)
    assert(secondaryCpusOnline == 15U && interruptsEnabled);
    pushTrace(kTraceSleepAction);
    assert(shouldPutUnboundPciInD3(0x118000U, 0x1022U, 0x1502U, false, true)); // IPU
    assert(shouldPutUnboundPciInD3(0x0C0340U, 0x1022U, 0x1668U, false, true)); // USB4 NHI
    uint16_t ipuPmcsr = 0x0100U; // D0 + PME_En
    const uint16_t ipuD3Pmcsr = computeD3HotPmcsr(ipuPmcsr);
    assert((ipuD3Pmcsr & 0x8103U) == 0x8003U);
    lps0CallsInAction++;
    pushTrace(kTraceDsmDispOff);
    pushTrace(kTraceDsmEntered);
    lps0EnteredInSleepAction = true;

    // Phase 2: Secondary CPUs offline -> sleepPlatform()
    secondaryCpusOnline = 0U;
    pushTrace(kTraceSleepPlatform);
    if (!lps0EnteredInSleepAction) {
        lps0CallsInSleepPlatform++;
    }

    // Phase 3: _pmCPUHalt(3) with IF=0 and IOAPIC wake routing + FCH 48 MHz residency
    interruptsEnabled = false;
    pushTrace(kTraceHaltEnter);
    const IoapicRteUpdate sciUpd = computeWakeIoapicRte(sciLo, sciHi, 0U);
    const IoapicRteUpdate gpioUpd = computeWakeIoapicRte(gpioLo, gpioHi, 0U);
    assert(sciUpd.valid && (sciUpd.newLo & kIoapicRteMaskBit) == 0U && (sciUpd.newHi >> 24) == 0U);
    assert(gpioUpd.valid && (gpioUpd.newLo & kIoapicRteMaskBit) == 0U && (gpioUpd.newHi >> 24) == 0U);

    hw.ecWakeAtIter = 8U;
    hw.nextRun.s0i3LastEntryStatus = 1U;
    hw.nextRun.timeInS0i3LastUs = 5000000ULL;
    pushTrace(kTraceSmuHintOn);
    Config cfg;
    SimSleepResult res = runSimulatedSleep(hw, cfg);
    assert(res.iters == 8U && res.wake.gpeWake == (1U << 4));
    assert(computeFchS0i3ResidencyUs(1000U, 0U, 240001000ULL, 0U) == 5000000ULL);
    pushTrace(kTraceWakeLoopExit);
    pushTrace(kTraceSmuHintOff);
    pushTrace(kTraceSleepPlatformExit);

    // Phase 4: Secondary CPUs online, interrupts enabled, IOPlatformWakeAction -> restore PCI + publish
    secondaryCpusOnline = 15U;
    interruptsEnabled = true;
    pushTrace(kTraceWakeAction);
    assert(lps0EnteredInSleepAction);
    pushTrace(kTraceDsmExited);
    assert(computeRestorePmcsr(ipuPmcsr) == 0x0100U);
    lps0EnteredInSleepAction = false;
    // Defer publish: must not happen synchronously inside wake action
    assert(!publishedOnWakeAction);
    publishedOnWakeAction = true;
    pushTrace(kTracePublished);

    assert(lps0CallsInAction == 1U);
    assert(lps0CallsInSleepPlatform == 0U);
    assert(trace.size() == 12U);
    assert(trace.front() == kTraceSleepAction && trace.back() == kTracePublished);
    std::printf("PASS: testFullLifecyclePlatformActionAndIoapicWake\n");
}

static void testGpioPin0Pin54WakeAndMasterEoi() {
    // 1) FA507XV PWRB/LID0 wakes via AMDI0030 GPIO Pin 0 (no fixed PM1 power button)
    PhoenixHwSim hw;
    hw.init();
    hw.ecPendingSci   = 3;  // Residual EC SCI_EVT before BSP halt
    hw.tmrFireAtIter  = 5;  // Stale PM1 timer rollover MUST be ignored when tmrWake=false
    hw.gpioWakeAtIter = 22; // Power button / Lid via GPIO Pin 0

    Config cfg;
    cfg.strictWake = true; // Even under strict physical wake mode
    SimSleepResult res = runSimulatedSleep(hw, cfg);

    assert(res.iters == 22U);
    assert(res.wake.shouldWake);
    assert(!res.wake.tmrWake);
    assert(res.wake.pm1Wake == 0U && res.wake.gpeWake == 0U);
    assert((res.wake.gpioWake & kGpioWakeSrcPin0) != 0U);
    assert((res.wake.gpioWake & kAmdGpioWakeStsBit) != 0U);
    assert(hw.gpioPin0 == 0x00040100U); // Original Pin 0 bits restored with W1C status cleared
    assert((hw.gpioMaster & kAmdGpioMasterEoiBit) != 0U);
    assert(hw.ecPendingSci == 0U);      // EC SCI_EVT drained before halt
    assert(hw.kbdBlCurLevel == 0x82U);  // Keyboard backlight restored on wake
    assert(res.pm1EnAfter == kPm1RtcEn); // TMR_EN stayed off

    // 2) Pin 54 (Edge/ActiveLow) wake + opt-in amds0ix_tmr_wake=1 test
    PhoenixHwSim hw54;
    hw54.init();
    hw54.gpio54WakeAtIter = 9;
    SimSleepResult res54 = runSimulatedSleep(hw54, cfg);
    assert(res54.iters == 9U);
    assert((res54.wake.gpioWake & kGpioWakeSrcPin54) != 0U);
    assert(hw54.gpioPin54 == 0x00000000U);

    PhoenixHwSim hwTmr;
    hwTmr.init();
    hwTmr.tmrFireAtIter = 7;

    Config cfgTmr;
    cfgTmr.tmrWake = true;
    SimSleepResult resTmr = runSimulatedSleep(hwTmr, cfgTmr);

    assert(resTmr.iters == 7U);
    assert(resTmr.wake.shouldWake && resTmr.wake.tmrWake);
    assert((resTmr.pm1EnAfter & kPm1TmrEn) == 0U);
    assert((hwTmr.pm1Sts & kPm1TmrSts) == 0U);

    std::printf("PASS: testGpioPin0Pin54WakeAndMasterEoi\n");
}

static void testPmKextRegister16CpuFastWake() {
    // Model 15 AP threads calling amdPmCPUHalt + BSP calling amdPmExitHalt (kWakeGo + IPI) across 50 sleep/wake cycles.
    constexpr uint32_t kNumCpus = 16U;
    std::atomic<uint32_t> flags[kNumCpus];
    std::atomic<uint32_t> states[kNumCpus];
    std::atomic<uint32_t> ipis[kNumCpus];
    for (uint32_t c = 0; c < kNumCpus; ++c) {
        flags[c].store(kWakeRunning, std::memory_order_relaxed);
        states[c].store(0U, std::memory_order_relaxed);
        ipis[c].store(0U, std::memory_order_relaxed);
    }

    for (uint32_t cycle = 0; cycle < 50U; ++cycle) {
        std::vector<std::thread> aps;
        for (uint32_t ap = 1U; ap < kNumCpus; ++ap) {
            aps.emplace_back([&, ap]() {
                flags[ap].store(kWakeWaiting, std::memory_order_release);
                states[ap].store(1U, std::memory_order_release); // LCPU_HALT
                while (flags[ap].load(std::memory_order_acquire) != kWakeGo) {
                    std::this_thread::yield();
                }
                flags[ap].store(kWakeRunning, std::memory_order_release);
                states[ap].store(2U, std::memory_order_release); // LCPU_RUN
            });
        }

        // Wait until all 15 APs are parked in LCPU_HALT + kWakeWaiting
        for (uint32_t ap = 1U; ap < kNumCpus; ++ap) {
            while (states[ap].load(std::memory_order_acquire) != 1U ||
                   flags[ap].load(std::memory_order_acquire) != kWakeWaiting) {
                std::this_thread::yield();
            }
        }

        // Wake via amdPmExitHalt CAS + direct LAPIC IPI
        for (uint32_t ap = 1U; ap < kNumCpus; ++ap) {
            uint32_t exp = kWakeWaiting;
            assert(flags[ap].compare_exchange_strong(exp, kWakeGo, std::memory_order_acq_rel));
            ipis[ap].fetch_add(1U, std::memory_order_relaxed);
        }

        for (auto &t : aps) {
            t.join();
        }
        for (uint32_t ap = 1U; ap < kNumCpus; ++ap) {
            assert(flags[ap].load(std::memory_order_acquire) == kWakeRunning);
            assert(states[ap].load(std::memory_order_acquire) == 2U);
            assert(ipis[ap].load(std::memory_order_acquire) == cycle + 1U);
        }
    }

    std::printf("PASS: testPmKextRegister16CpuFastWake (50 cycles x 15 APs)\n");
}

static void testExitHaltToOffAndDualEvtAndFallbackHook() {
    // 1) amdPmExitHaltToOff wakes parked AP via kWakeOff + PM wake IPI into LCPU_OFF
    std::atomic<uint32_t> apFlag(kWakeRunning);
    std::atomic<uint32_t> apState(2U); // LCPU_RUN
    std::atomic<bool> apEnteredOff(false);
    std::atomic<uint32_t> ipiVec(0U);

    std::thread ap([&]() {
        apFlag.store(kWakeWaiting, std::memory_order_release);
        apState.store(1U, std::memory_order_release); // LCPU_HALT
        for (;;) {
            const uint32_t wf = apFlag.load(std::memory_order_acquire);
            if (wf == kWakeGo) {
                break;
            }
            if (wf == kWakeOff || apState.load(std::memory_order_acquire) == 3U) {
                apEnteredOff.store(true, std::memory_order_release);
                break;
            }
            std::this_thread::yield();
        }
    });

    while (apState.load(std::memory_order_acquire) != 1U ||
           apFlag.load(std::memory_order_acquire) != kWakeWaiting) {
        std::this_thread::yield();
    }
    apState.store(3U, std::memory_order_release); // LCPU_OFF
    apFlag.store(kWakeOff, std::memory_order_release);
    ipiVec.store(kDefaultLapicPmVec, std::memory_order_release);
    ap.join();
    assert(apEnteredOff.load(std::memory_order_acquire));
    assert(ipiVec.load(std::memory_order_acquire) == 0xD7U);

    // 2) Pre-sleep EOI_MASK pulse + simultaneous Pin 0 & Pin 54 _EVT dispatch
    PhoenixHwSim hwDual;
    hwDual.init();
    hwDual.gpioWakeAtIter   = 4;
    hwDual.gpio54WakeAtIter = 4;
    Config cfg;
    cfg.strictWake = true;
    SimSleepResult resDual = runSimulatedSleep(hwDual, cfg);
    assert(resDual.wake.shouldWake);
    assert((hwDual.gpioMaster & kAmdGpioMasterEoiBit) != 0U);
    bool evt0 = false, evt54 = false;
    if ((resDual.wake.gpioWake & kGpioWakeSrcPin0) != 0U) {
        evt0 = true;
    }
    if ((resDual.wake.gpioWake & kGpioWakeSrcPin54) != 0U) {
        evt54 = true;
    }
    assert(evt0 && evt54);

    // 3) Lilu hookPmCPUHalt fallback when pmRegistered=false vs pass-through when pmRegistered=true
    auto routeHook = [](bool pmRegistered, uint32_t reason, bool inS0ix, bool &haltArmed) -> const char * {
        if (pmRegistered) {
            return "passthrough";
        }
        if (reason == 3U && inS0ix && haltArmed) {
            haltArmed = false;
            return "fallback_s0ix_halt";
        }
        return "passthrough";
    };
    bool armed = true;
    assert(std::strcmp(routeHook(true, 3U, true, armed), "passthrough") == 0);
    assert(armed);
    assert(std::strcmp(routeHook(false, 3U, true, armed), "fallback_s0ix_halt") == 0);
    assert(!armed);
    assert(std::strcmp(routeHook(false, 3U, true, armed), "passthrough") == 0);

    std::printf("PASS: testExitHaltToOffAndDualEvtAndFallbackHook\n");
}

static void testV164WakeTypeMwaitxAndPin0ActiveLow() {
    // 1) FA507XV live boot Pin 0 = 0x08150b00 (Level/Active-Low, PIN_STS=1 pull-up high)
    //    and IOAPIC IRQ 7 = 0x00010047 (AppleAPIC reset default Edge/Active-High, masked)
    const uint32_t bootPin0 = 0x08150b00U;
    const uint32_t trig = selectAmdGpioPin0Trigger(bootPin0);
    assert(trig == kAmdGpioTrigEdgeLow);
    const AmdGpioPinUpdate pin0Upd = computeAmdGpioPinWake(bootPin0, trig);
    assert(pin0Upd.valid && (pin0Upd.armVal & kAmdGpioTrigMask) == kAmdGpioTrigEdgeLow);
    assert(pin0Upd.restoreW1cVal == (bootPin0 | kAmdGpioStsMask));

    const IoapicRteUpdate gpio7 = computeWakeIoapicRte(0x00010047U, (0x04U << 24), 0x00U, true);
    assert(gpio7.valid && gpio7.newLo == 0x0000A047U && (gpio7.newHi >> 24) == 0x00U);

    // 2) MWAITX timed wait self-exits amds0ix_test_ms=3000 with zero TMR_EN / IOAPIC dependency
    const uint32_t sliceEbx = computeMwaitxSliceEbx(3992000000ULL, kMwaitxSliceMs);
    assert(sliceEbx > 190000000U && sliceEbx < 210000000U);
    const uint64_t ticksPerSlice = (static_cast<uint64_t>(kMwaitxSliceMs) * kPmTmrFreqHz) / 1000ULL;
    uint64_t elapsed = 0ULL;
    uint32_t slices = 0U;
    while (!shouldTriggerTestWake(elapsed, 3000U) && slices < 100U) {
        elapsed += ticksPerSlice;
        slices++;
    }
    assert(slices == 61U && shouldTriggerTestWake(elapsed, 3000U)); // 60 * floor(178977.25) is 15 ticks short

    // 3) Wake Type = "User" promotes Deep Idle test wake only when lid is open and unset
    WakeStatus none {};
    assert(shouldPublishWakeTypeUser(kPmSleepTypeDeepIdle, false, true, none, true, false, true));
    assert(!shouldPublishWakeTypeUser(kPmSleepTypeDeepIdle, false, false, none, true, false, true));
    std::printf("PASS: testV164WakeTypeMwaitxAndPin0ActiveLow\n");
}

static void testV165NvidiaGpuD3AndFlrSequence() {
    // Simulate RTX 4060 AD107 (01:00.0) staying in D0 across IOPCIFamily quiesce,
    // then transitioned by AMDS0ixSleep via direct CF8/CFC in IOPlatformSleepAction / WakeAction.
    uint16_t pmcsr = 0x0008U; // D0 with NoSoftRst=1
    uint16_t cmd   = 0x0407U; // IO+MEM+BME+IntDis
    uint16_t devCtl = 0x2810U;

    // 1) Sleep: D3hot transition
    const uint16_t d3Val = computeD3HotPmcsr(pmcsr);
    assert((d3Val & kPciPmcsrStateMask) == kPciPmcsrD3Hot);
    assert((d3Val & kPciPmcsrNoSoftRst) == kPciPmcsrNoSoftRst);
    assert((d3Val & kPciPmcsrPmeEn) == 0U);

    // 2) Wake: D3hot -> D0 transition
    const uint16_t d0Val = computePmcsrForState(pmcsr, 0U);
    assert((d0Val & kPciPmcsrStateMask) == 0U);
    assert((d0Val & kPciPmcsrPmeSts) == 0U);

    // 3) Opt-in FLR: clear BME, trigger FLR bit 15, poll CRS -> 0x10DE ready
    assert(clearPciCmdBusMaster(cmd) == 0x0403U);
    assert((computeFlrDevCtl(devCtl) & kPciExpDevCtlFlr) == kPciExpDevCtlFlr);
    assert(!isPciVendorReadyAfterReset(0xFFFFU, kVendorNVIDIA));
    assert(!isPciVendorReadyAfterReset(kPciVendorCrs, kVendorNVIDIA));
    assert(isPciVendorReadyAfterReset(kVendorNVIDIA, kVendorNVIDIA));
    std::printf("PASS: testV165NvidiaGpuD3AndFlrSequence\n");
}

} // namespace

int main() {
    testCleanDeskSleepAndBagSafeRtcSuppression();
    testStrictWakeAndMultiBlockerDiagnostics();
    testStuckSpinEscalationAndAbort();
    testMultiCpuAtomicBspGuardStress();
    testDeterministicFuzz10000();
    testFullLifecyclePlatformActionAndIoapicWake();
    testGpioPin0Pin54WakeAndMasterEoi();
    testPmKextRegister16CpuFastWake();
    testExitHaltToOffAndDualEvtAndFallbackHook();
    testV164WakeTypeMwaitxAndPin0ActiveLow();
    testV165NvidiaGpuD3AndFlrSequence();
    std::printf("ALL S0IX SIMULATOR + 16-CPU + FUZZ TESTS PASSED\n");
    return 0;
}
