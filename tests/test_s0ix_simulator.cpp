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
    uint32_t constraints    = 0x01FFFFFFU; // 25 Phoenix IP blocks
    uint32_t dramLo         = 0x40000000U;
    uint32_t dramHi         = 0x00000000U;
    uint32_t osHintActive   = 0U;
    uint32_t logResetCount  = 0U;
    uint32_t logStartCount  = 0U;
    uint32_t logDumpCount   = 0U;
    SmuMetricsTable smuDram = {};
    SmuMetricsTable nextRun = {};

    // ACPI FADT + PM1 + GPE0 + 24-bit PM Timer
    uint16_t pm1Sts         = 0;
    uint16_t pm1En          = kPm1RtcEn;   // RTC alarm originally enabled by macOS
    uint32_t gpe0Sts        = 0;
    uint32_t gpe0En         = (1U << 4);   // EC0 / LID0 GPE 0x4
    uint32_t pmTmr          = 0;
    uint32_t lapicIrr[7]    = {};

    bool     inSleep           = false;
    uint32_t rtcFireAtIter     = 0;
    uint32_t ecWakeAtIter      = 0;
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
            gpe0Sts |= (1U << 4); // EC0 / LID / PWRB GPE 0x4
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
    hw.pm1En = newPm1En;

    if (cfg.ecWake) {
        hw.gpe0En |= (1U << 4);
        hw.gpe0Sts = 0; // W1C residual GPE from LPS0 _DSM Entry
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
        res.wake = evaluateWakeStatus(hw.pm1Sts, gpePending, irrDelta, cfg.rtcWake, cfg.strictWake);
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

    if (res.wake.pm1Wake == 0) {
        hw.pm1En = savedPm1En;
    } else if (!cfg.rtcWake && (savedPm1En & kPm1RtcEn) != 0U) {
        hw.pm1En |= kPm1RtcEn;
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
    hw.nextRun.timeConditionNotMetLastUs[2]  = 3400;  // GFX
    hw.nextRun.timeConditionNotMetLastUs[11] = 800;   // USB3_0
    hw.nextRun.timeConditionNotMetLastUs[17] = 50;    // USB4_0
    hw.nextRun.timeConditionNotMetLastUs[30] = 9999;  // Unconstrained bit (masked out by 0x01FFFFFF)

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
    assert(std::strcmp(fullBuf, "DISPLAY:12000us GFX:3400us USB3_0:800us USB4_0:50us") == 0);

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
    }
    std::printf("PASS: testDeterministicFuzz10000\n");
}

} // namespace

int main() {
    testCleanDeskSleepAndBagSafeRtcSuppression();
    testStrictWakeAndMultiBlockerDiagnostics();
    testStuckSpinEscalationAndAbort();
    testMultiCpuAtomicBspGuardStress();
    testDeterministicFuzz10000();
    std::printf("ALL S0IX SIMULATOR + 16-CPU + FUZZ TESTS PASSED\n");
    return 0;
}
