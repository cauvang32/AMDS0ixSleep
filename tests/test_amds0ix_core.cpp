#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "../AMDS0ixSleep/AMDS0ixCore.hpp"

using namespace AMDS0ix;

static void testFadtAndSmuMetricsOffsets() {
    static_assert(sizeof(AcpiFadtLayout) == 0x74, "FADT slice size");
    assert(offsetof(AcpiFadtLayout, sciInterrupt) == 0x2E);
    assert(offsetof(AcpiFadtLayout, pm1aEventBlock) == 0x38);
    assert(offsetof(AcpiFadtLayout, pm1bEventBlock) == 0x3C);
    assert(offsetof(AcpiFadtLayout, pmTimerBlock) == 0x4C);
    assert(offsetof(AcpiFadtLayout, gpe0Block) == 0x50);
    assert(offsetof(AcpiFadtLayout, pm1EventLength) == 0x58);
    assert(offsetof(AcpiFadtLayout, gpe0BlockLength) == 0x5C);
    assert(offsetof(AcpiFadtLayout, flags) == 0x70);
    assert(kFadtFlagTmrValExt == (1U << 8));

    static_assert(sizeof(SmuMetricsTable) == 0x250, "SmuMetricsTable size");
    assert(offsetof(SmuMetricsTable, tableVersion) == 0x00);
    assert(offsetof(SmuMetricsTable, hintCount) == 0x04);
    assert(offsetof(SmuMetricsTable, s0i3LastEntryStatus) == 0x08);
    assert(offsetof(SmuMetricsTable, timeEnteringS0i3LastUs) == 0x10);
    assert(offsetof(SmuMetricsTable, timeToResumeLastUs) == 0x20);
    assert(offsetof(SmuMetricsTable, timeInS0i3LastUs) == 0x30);
    assert(offsetof(SmuMetricsTable, timeInSwDripsLastUs) == 0x40);
    assert(offsetof(SmuMetricsTable, timeConditionNotMetLastUs) == 0x50);
    assert(offsetof(SmuMetricsTable, timeConditionNotMetTotalUs) == 0x150);
    std::printf("PASS: testFadtAndSmuMetricsOffsets\n");
}

static void testUuidWireOrder() {
    // MSFT 11e00d56-ce64-47ce-837b-1f898f9aa461
    const uint8_t expectedMsft[16] = {
        0x56, 0x0D, 0xE0, 0x11, 0x64, 0xCE, 0xCE, 0x47,
        0x83, 0x7B, 0x1F, 0x89, 0x8F, 0x9A, 0xA4, 0x61
    };
    assert(std::memcmp(kUuidMsftLps0, expectedMsft, 16) == 0);

    // AMD e3f32452-febc-43ce-9039-932122d37721
    const uint8_t expectedAmd[16] = {
        0x52, 0x24, 0xF3, 0xE3, 0xBC, 0xFE, 0xCE, 0x43,
        0x90, 0x39, 0x93, 0x21, 0x22, 0xD3, 0x77, 0x21
    };
    assert(std::memcmp(kUuidAmdLps0, expectedAmd, 16) == 0);
    std::printf("PASS: testUuidWireOrder\n");
}

static void testLps0ExitSequence() {
    constexpr Lps0DsmCall expected[] = {
        { Lps0DsmVendor::Amd,       static_cast<uint8_t>(kAmdFnExit) },
        { Lps0DsmVendor::Microsoft, static_cast<uint8_t>(kMsftFnExit) },
        { Lps0DsmVendor::Microsoft, static_cast<uint8_t>(kMsftFnTurnOnDisplay) },
        { Lps0DsmVendor::Microsoft, static_cast<uint8_t>(kMsftFnMsExit) },
        { Lps0DsmVendor::Microsoft, static_cast<uint8_t>(kMsftFnDisplayOn) },
        { Lps0DsmVendor::Amd,       static_cast<uint8_t>(kAmdFnDisplayOn) },
    };
    static_assert(sizeof(kLps0ExitSequence) / sizeof(kLps0ExitSequence[0]) ==
                  sizeof(expected) / sizeof(expected[0]));
    for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i) {
        assert(kLps0ExitSequence[i].vendor == expected[i].vendor);
        assert(kLps0ExitSequence[i].function == expected[i].function);
    }
    std::printf("PASS: testLps0ExitSequence\n");
}

static void testSupportedPmcAndS0ixPrerequisites() {
    assert(isSupportedPmcRootDevice(kDevPhoenixRoot));
    assert(isSupportedPmcRootDevice(kDevRembrandtRoot));
    assert(isSupportedPmcRootDevice(kDevStrixRoot));
    assert(!isSupportedPmcRootDevice(0x1453U));
    assert(pmcMessageRegisterForDevice(kDevPhoenixRoot) == kPhoenixMsgReg);
    assert(pmcMessageRegisterForDevice(kDevRembrandtRoot) == kPhoenixMsgReg);
    assert(pmcMessageRegisterForDevice(kDevStrixRoot) == 0x938U);

    assert(!areS0ixPrerequisitesReady(true, false, true, true, true, true, false, true, false, true));
    assert(!areS0ixPrerequisitesReady(true, true, false, true, true, true, false, true, false, true));
    assert(!areS0ixPrerequisitesReady(true, true, true, false, true, true, false, true, false, true));
    assert(!areS0ixPrerequisitesReady(true, true, true, true, true, false, false, true, false, true));
    assert(!areS0ixPrerequisitesReady(true, true, true, true, true, true, false, false, false, true));
    assert(!areS0ixPrerequisitesReady(true, true, true, true, true, true, false, true, false, false));
    assert(areS0ixPrerequisitesReady(true, true, true, true, true, true, false, true, false, true));
    assert(areS0ixPrerequisitesReady(true, true, true, true, false, false, true, false, true, false));
    std::printf("PASS: testSupportedPmcAndS0ixPrerequisites\n");
}

static void testComputePmcMmioPhysAndDramPhys() {
    assert(computePmcMmioPhys(0xFED00001U, 0x00000000U) == 0xFED10000ULL);
    assert(computePmcMmioPhys(0x80000000U, 0x00010004U) == 0x000480010000ULL);
    assert(computePmcMmioPhys(0x00000000U, 0x00000000U) == 0ULL);
    assert(computePmcMmioPhys(0x000FFFFFU, 0xFFFF0000U) == 0ULL);
    assert(computePmcMmioPhys(0xFFFFFFFFU, 0xFFFFFFFFU) == 0ULL);

    assert(validateSmuDramPhys(0x12340000U, 0x00000004U) == 0x000412340000ULL);
    assert(validateSmuDramPhys(0x00000000U, 0x00000000U) == 0ULL);
    assert(validateSmuDramPhys(0xFFFFFFFFU, 0xFFFFFFFFU) == 0ULL);
    assert(validateSmuDramPhys(0x00080000U, 0x00000000U) == 0ULL); // < 1 MiB rejected
    assert(validateSmuDramPhys(0x00000000U, 0x00000100U) == 0ULL); // >= 1 TiB rejected
    std::printf("PASS: testComputePmcMmioPhysAndDramPhys\n");
}

static void testRemapAcpiSleepState() {
    assert(remapAcpiSleepState(1U, 3U) == 0U);
    assert(remapAcpiSleepState(2U, 3U) == 0U);
    assert(remapAcpiSleepState(3U, 3U) == 0U);
    assert(remapAcpiSleepState(7U, 3U) == 0U);

    // S4 (4) and S5 (5) must NEVER be remapped
    assert(remapAcpiSleepState(4U, 4U) == 4U);
    assert(remapAcpiSleepState(5U, 4U) == 4U);
    assert(remapAcpiSleepState(6U, 5U) == 5U);
    assert(remapAcpiSleepState(4U, 3U) == 3U);
    assert(remapAcpiSleepState(3U, 0U) == 0U);
    std::printf("PASS: testRemapAcpiSleepState\n");
}

static void testIrrDeltaAndBagSafeWakeEval() {
    uint32_t snap[7] = {0, 0, 0, 0, 0, 0, 0};
    uint32_t cur[7]  = {0, 0, 0, 0, 0, 0, 0};

    cur[6] = 0xFFFF0000U;
    assert(computeIrrDelta(cur, snap) == 0U);

    cur[0] = (1U << 9);
    const uint32_t delta = computeIrrDelta(cur, snap);
    assert(delta != 0U && (delta >> 24) == 0x29U);

    snap[0] = (1U << 9);
    assert(computeIrrDelta(cur, snap) == 0U);

    // Bag-safe default: allowRtcWake=false MUST ignore kPm1RtcSts
    WakeStatus wsRtcBlocked = evaluateWakeStatus(kPm1RtcSts, 0U, 0U, false, false);
    assert(!wsRtcBlocked.shouldWake);

    // When allowRtcWake=true, kPm1RtcSts triggers wake
    WakeStatus wsRtcAllowed = evaluateWakeStatus(kPm1RtcSts, 0U, 0U, true, false);
    assert(wsRtcAllowed.shouldWake && wsRtcAllowed.pm1Wake == kPm1RtcSts);

    // Strict physical wake mode ignores stray IRR wakes, keeps PM1 PWRBTN + GPE0 EC0
    WakeStatus wsStrictIrr = evaluateWakeStatus(0U, 0U, delta, false, true);
    assert(!wsStrictIrr.shouldWake);

    WakeStatus wsStrictPwr = evaluateWakeStatus(kPm1PwrBtnSts, 0U, delta, false, true);
    assert(wsStrictPwr.shouldWake && wsStrictPwr.pm1Wake == kPm1PwrBtnSts && wsStrictPwr.irrWake == 0U);

    WakeStatus wsStrictGpe = evaluateWakeStatus(0U, (1U << 4), 0U, false, true);
    assert(wsStrictGpe.shouldWake && wsStrictGpe.gpeWake == (1U << 4));

    // AMDI0030 GPIO Pin 0 (PWRB/LID0) & Pin 54 (MP2C/PWRB) physical wake
    WakeStatus wsGpio = evaluateWakeStatus(0U, 0U, 0U, false, true, kGpioWakeSrcPin0 | kAmdGpioWakeStsBit, false);
    assert(wsGpio.shouldWake && (wsGpio.gpioWake & kGpioWakeSrcPin0) != 0U && !wsGpio.tmrWake);

    // Diagnostic PM1 timer rollover wake must stay ignored unless allowTmrWake=true
    WakeStatus wsTmrBlocked = evaluateWakeStatus(kPm1TmrSts, 0U, 0U, false, false, 0U, false);
    assert(!wsTmrBlocked.shouldWake && !wsTmrBlocked.tmrWake);

    WakeStatus wsTmrAllowed = evaluateWakeStatus(kPm1TmrSts, 0U, 0U, false, true, 0U, true);
    assert(wsTmrAllowed.shouldWake && wsTmrAllowed.tmrWake && wsTmrAllowed.pm1Wake == 0U);

    // Pin 0 (Edge/ActiveHigh) & Pin 54 (Edge/ActiveLow) compute & W1C restore helpers
    assert(!computeAmdGpioPinWake(0xFFFFFFFFU, kAmdGpioTrigEdgeHigh).valid);
    const AmdGpioPinUpdate pin0Zero = computeAmdGpioPinWake(0x00000000U, kAmdGpioTrigEdgeHigh);
    assert(pin0Zero.valid);
    assert((pin0Zero.armVal & kAmdGpioWakeArmBits) == kAmdGpioWakeArmBits);
    assert((pin0Zero.armVal & kAmdGpioTrigMask) == kAmdGpioTrigEdgeHigh);
    assert(pin0Zero.restoreW1cVal == kAmdGpioStsMask);

    const uint32_t origPin0 = 0x10040200U; // Previously misconfigured level/active-low + stale INT_STS
    const AmdGpioPinUpdate pin0 = computeAmdGpioPinWake(origPin0, kAmdGpioTrigEdgeHigh);
    assert(pin0.valid);
    assert((pin0.armVal & kAmdGpioWakeArmBits) == kAmdGpioWakeArmBits);
    assert((pin0.armVal & kAmdGpioStsMask) == kAmdGpioStsMask);
    assert((pin0.armVal & kAmdGpioTrigMask) == kAmdGpioTrigEdgeHigh); // Caller-selected trigger honored
    assert((pin0.armVal & 0x00040000U) == 0x00040000U);              // Pull/debounce preserved
    assert(pin0.restoreW1cVal == (origPin0 | kAmdGpioStsMask));       // W1C clears latched status on restore

    // FA507XV live boot Pin 0 = 0x08150b00 (Level, Active-Low, PIN_STS=1 pull-up high)
    assert(selectAmdGpioPin0Trigger(0x08150b00U) == kAmdGpioTrigEdgeLow);
    assert(selectAmdGpioPin0Trigger(0x00010000U) == kAmdGpioTrigEdgeLow); // PIN_STS=1 idles high
    assert(selectAmdGpioPin0Trigger(0x00000400U) == kAmdGpioTrigActiveBoth);
    assert(selectAmdGpioPin0Trigger(0x00000000U) == kAmdGpioTrigEdgeHigh);
    assert(selectAmdGpioPin0Trigger(0xFFFFFFFFU) == kAmdGpioTrigEdgeLow);
    const AmdGpioPinUpdate pin0Fa = computeAmdGpioPinWake(0x08150b00U, selectAmdGpioPin0Trigger(0x08150b00U));
    assert(pin0Fa.valid);
    assert((pin0Fa.armVal & kAmdGpioTrigMask) == kAmdGpioTrigEdgeLow);
    assert((pin0Fa.armVal & kAmdGpioWakeArmBits) == kAmdGpioWakeArmBits);
    assert((pin0Fa.armVal & kAmdGpioStsMask) == kAmdGpioStsMask);
    assert(pin0Fa.restoreW1cVal == (0x08150b00U | kAmdGpioStsMask));

    const uint32_t origPin54 = 0x00000000U;
    const AmdGpioPinUpdate pin54 = computeAmdGpioPinWake(origPin54, kAmdGpioTrigEdgeLow);
    assert(pin54.valid);
    assert((pin54.armVal & kAmdGpioWakeArmBits) == kAmdGpioWakeArmBits);
    assert((pin54.armVal & kAmdGpioTrigMask) == kAmdGpioTrigEdgeLow); // Edge, ActiveLow per SSDT_15 Pin 0x36
    assert(pin54.restoreW1cVal == kAmdGpioStsMask);

    assert(detectAmdGpioWake(0xFFFFFFFFU, 0xFFFFFFFFU, 0xFFFFFFFFU, 0xFFFFFFFFU) == 0U);
    assert(detectAmdGpioWake(0x00040100U, 0x00040200U, 0U, 0U) == 0U);
    assert((detectAmdGpioWake(kAmdGpioIntStsBit, 0U, 0U, 0U) & (kGpioWakeSrcPin0 | kAmdGpioIntStsBit)) ==
           (kGpioWakeSrcPin0 | kAmdGpioIntStsBit));
    assert(detectAmdGpioWake(0x00040100U, 0U, 1U, 0U) == kGpioWakeSrcPin0);
    assert((detectAmdGpioWake(0U, kAmdGpioWakeStsBit, 0U, 0U) & (kGpioWakeSrcPin54 | kAmdGpioWakeStsBit)) ==
           (kGpioWakeSrcPin54 | kAmdGpioWakeStsBit));
    assert(detectAmdGpioWake(0U, 0U, 0U, (1U << (kAmdGpioPin54Idx - 32U))) == kGpioWakeSrcPin54);
    const uint32_t bothGpio = detectAmdGpioWake(kAmdGpioIntStsBit, kAmdGpioWakeStsBit, 1U, (1U << (kAmdGpioPin54Idx - 32U)));
    assert((bothGpio & kGpioWakeSrcPin0) != 0U && (bothGpio & kGpioWakeSrcPin54) != 0U);

    // Verified Tahoe BootKernelExtensions.kc LAPIC PM wake vector & exitHaltToOff sentinel
    static_assert(kLapicPmVecOffset == 0x07U, "PM IPI vector offset must be 7");
    static_assert(kDefaultLapicPmVec == 0xD7U, "Tahoe default PM IPI vector must be 0xD7");
    static_assert(kWakeOff != kWakeGo && kWakeOff != kWakeWaiting && kWakeOff != kWakeRunning,
                  "kWakeOff must be distinct from other wake slot states");

    std::printf("PASS: testIrrDeltaAndBagSafeWakeEval\n");
}

static void testFormatSmuBlockers() {
    static_assert((sizeof(kPhoenixIpBlocks) / sizeof(kPhoenixIpBlocks[0])) == 22U,
                  "Phoenix soc15_ip_blk must have 22 IP blocks");
    assert(std::strcmp(kPhoenixIpBlocks[0].name, "DISPLAY") == 0);
    assert(std::strcmp(kPhoenixIpBlocks[4].name, "ACP") == 0);
    assert(std::strcmp(kPhoenixIpBlocks[9].name, "USB3_0") == 0);
    assert(std::strcmp(kPhoenixIpBlocks[15].name, "USB4_0") == 0);
    assert(std::strcmp(kPhoenixIpBlocks[19].name, "IPU") == 0);
    assert(std::strcmp(kPhoenixIpBlocks[21].name, "VPE") == 0);

    SmuMetricsTable m {};
    char buf[128];

    // No blockers
    assert(formatSmuBlockers(m, 0U, buf, sizeof(buf)) == 0U);
    assert(std::strcmp(buf, "") == 0);

    // DISPLAY (bit 0), USB4_0 (bit 15), IPU (bit 19), plus bit 27 (>21 fallback)
    m.timeConditionNotMetLastUs[0]  = 1250ULL;
    m.timeConditionNotMetLastUs[2]  = 9999ULL; // Not in activeConstraints -> filtered
    m.timeConditionNotMetLastUs[15] = 45000ULL;
    m.timeConditionNotMetLastUs[19] = 320ULL;
    m.timeConditionNotMetLastUs[27] = 77ULL;

    const uint32_t mask = (1U << 0) | (1U << 15) | (1U << 19) | (1U << 27);
    const uint32_t cnt = formatSmuBlockers(m, mask, buf, sizeof(buf));
    assert(cnt == 4U);
    assert(std::strcmp(buf, "DISPLAY:1250us USB4_0:45000us IPU:320us IP27:77us") == 0);

    // Tiny buffer safe truncation
    char tiny[12];
    const uint32_t cntTiny = formatSmuBlockers(m, mask, tiny, sizeof(tiny));
    assert(cntTiny == 4U);
    assert(tiny[sizeof(tiny) - 1] == '\0');
    assert(std::strncmp(tiny, "DISPLAY:125", 11) == 0);

    std::printf("PASS: testFormatSmuBlockers\n");
}

static void testIdleEscalation() {
    IdleEscalationState noIbe(IdleMode::Mwait, false);
    assert(noIbe.mode == IdleMode::C3);

    IdleEscalationState esc(IdleMode::C3, true);
    for (uint32_t i = 1; i < IdleEscalationState::kMwaitThreshold; ++i) {
        assert(esc.recordIteration(10U));
        assert(esc.mode == IdleMode::C3);
    }
    assert(esc.recordIteration(10U));
    assert(esc.mode == IdleMode::Mwait);

    assert(esc.recordIteration(kPmTmrFastSpinTicks + 100U));
    assert(esc.fastSpins == 0U);

    for (uint32_t i = 1; i < IdleEscalationState::kAbortThreshold; ++i) {
        assert(esc.recordIteration(5U));
        assert(!esc.abortedSpin);
    }
    assert(!esc.recordIteration(5U));
    assert(esc.abortedSpin);

    std::printf("PASS: testIdleEscalation\n");
}

static void testWakeIoapicRteAndCmosTrace() {
    // Reject vectors < 0x20 or >= 0xF0 (never unmask unallocated/exception vectors)
    assert(!computeWakeIoapicRte(kIoapicRteMaskBit | 0x00U, 0U, 0U).valid);
    assert(!computeWakeIoapicRte(kIoapicRteMaskBit | 0x1FU, 0U, 0U).valid);
    assert(!computeWakeIoapicRte(kIoapicRteMaskBit | 0xF0U, 0U, 0U).valid);
    assert(!computeWakeIoapicRte(kIoapicRteMaskBit | 0xFFU, 0U, 0U).valid);

    // Physical destination mode: unmask + route destination to BSP APIC ID (e.g. 0)
    const uint32_t origPhysLo = kIoapicRteMaskBit | (1U << 15) | (1U << 13) | 0x47U; // level, active-low, vec 0x47
    const uint32_t origPhysHi = (0x0AU << 24) | 0x00123456U;
    const IoapicRteUpdate updPhys = computeWakeIoapicRte(origPhysLo, origPhysHi, 0x00U);
    assert(updPhys.valid);
    assert((updPhys.newLo & kIoapicRteMaskBit) == 0U);
    assert((updPhys.newLo & 0xFFU) == 0x47U);
    assert((updPhys.newHi >> 24) == 0x00U);
    assert((updPhys.newHi & 0x00FFFFFFU) == 0x00123456U);

    // Logical destination mode (bit 11 = 1): unmask while preserving logical dest field
    const uint32_t origLogLo = kIoapicRteMaskBit | (1U << 11) | 0x51U;
    const uint32_t origLogHi = (0xFFU << 24);
    const IoapicRteUpdate updLog = computeWakeIoapicRte(origLogLo, origLogHi, 0x00U);
    assert(updLog.valid);
    assert((updLog.newLo & kIoapicRteMaskBit) == 0U);
    assert(updLog.newHi == origLogHi);

    // AMDI0030 IRQ 7 left at AppleAPIC reset default 0x00010047 (Edge/Active-High, masked)
    // forceLevelLow=true must unmask AND set Level-Triggered + Active-Low (0xA000)
    const IoapicRteUpdate updGpio7 = computeWakeIoapicRte(0x00010047U, (0x02U << 24), 0x00U, true);
    assert(updGpio7.valid);
    assert(updGpio7.newLo == 0x0000A047U);
    assert((updGpio7.newHi >> 24) == 0x00U);
    // forceLevelLow=false preserves original trigger/polarity (e.g. SCI or edge IRQ)
    const IoapicRteUpdate updEdge = computeWakeIoapicRte(0x00010047U, 0U, 0x00U, false);
    assert(updEdge.valid && updEdge.newLo == 0x00000047U);

    // Extended CMOS trace index & value safety guards
    assert(!isValidTraceIndex(0x00U));
    assert(!isValidTraceIndex(0x60U));
    assert(!isValidTraceIndex(0x7FU));
    assert(isValidTraceIndex(0x80U));
    assert(isValidTraceIndex(0x9CU));
    assert(isValidTraceIndex(0xFFU));
    assert(!isValidTraceIndex(0x100U));

    assert(isSafeTraceSlotValue(0x00U));
    assert(isSafeTraceSlotValue(kTraceBoot));
    assert(isSafeTraceSlotValue(kTracePublished));
    assert(!isSafeTraceSlotValue(0x55U));
    assert(!isSafeTraceSlotValue(0xB0U));

    assert(std::strcmp(traceStageName(kTraceBoot), "boot_init") == 0);
    assert(std::strcmp(traceStageName(kTraceSleepAction), "sleep_action_start") == 0);
    assert(std::strcmp(traceStageName(kTraceD3Entered), "d3_entered") == 0);
    assert(std::strcmp(traceStageName(kTraceDsmDispOff), "dsm_display_off") == 0);
    assert(std::strcmp(traceStageName(kTraceDsmEntered), "dsm_entered") == 0);
    assert(std::strcmp(traceStageName(kTraceSleepPlatform), "sleep_platform_enter") == 0);
    assert(std::strcmp(traceStageName(kTraceHaltEnter), "halt_enter") == 0);
    assert(std::strcmp(traceStageName(kTraceSmuLogStart), "smu_log_start") == 0);
    assert(std::strcmp(traceStageName(kTraceSmuHintOn), "smu_os_hint_1") == 0);
    assert(std::strcmp(traceStageName(kTraceIdleFirstWake), "idle_first_wake") == 0);
    assert(std::strcmp(traceStageName(kTraceWakeLoopExit), "wake_loop_exit") == 0);
    assert(std::strcmp(traceStageName(kTraceSmuHintOff), "smu_os_hint_0") == 0);
    assert(std::strcmp(traceStageName(kTraceSleepPlatformExit), "sleep_platform_exit") == 0);
    assert(std::strcmp(traceStageName(kTraceWakeAction), "wake_action_start") == 0);
    assert(std::strcmp(traceStageName(kTraceDsmExited), "dsm_exited") == 0);
    assert(std::strcmp(traceStageName(kTracePublished), "telemetry_published") == 0);
    std::printf("PASS: testWakeIoapicRteAndCmosTrace\n");
}

static void testExtractCpuHaltStateOffset() {
    // Real macOS Tahoe _pmCPUHalt machine code prefix (0xffffff80004d7fa0..0xffffff80004d8017)
    static const uint8_t kTahoePmCPUHalt[] = {
        0x55, 0x48, 0x89, 0xe5, 0x53, 0x50, 0x65, 0x48, 0x8b, 0x1c, 0x25, 0x00, 0x00, 0x00, 0x00,
        0x83, 0xff, 0x02, 0x74, 0x14, 0x83, 0xff, 0x01, 0x75, 0x1f,
        0xc7, 0x83, 0xe8, 0x15, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, // mov dword [rbx+0x15e8], 3
        0x0f, 0x09, 0xf4, 0xeb, 0x3c,
        0xc7, 0x83, 0xe8, 0x15, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, // mov dword [rbx+0x15e8], 3
        0xfa, 0x0f, 0x09, 0xf4, 0xeb, 0x2c,
        0xfa, 0x90, 0x90, 0x90, 0x90,
        0x0f, 0x09,
        0xc7, 0x83, 0xe8, 0x15, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, // mov dword [rbx+0x15e8], 1
        0x0f, 0x09, 0xf4,
    };
    assert(extractCpuHaltStateOffset(kTahoePmCPUHalt, sizeof(kTahoePmCPUHalt)) == 0x15e8U);

    // Negative: missing imm32==1 store -> must return 0
    static const uint8_t kOnlyThree[] = {
        0xc7, 0x83, 0xe8, 0x15, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
        0xc7, 0x83, 0xe8, 0x15, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
        0x90, 0x90, 0x90, 0x90,
    };
    assert(extractCpuHaltStateOffset(kOnlyThree, sizeof(kOnlyThree)) == 0U);

    // Negative: mismatched offsets -> must return 0
    static const uint8_t kMismatch[] = {
        0xc7, 0x83, 0xe8, 0x15, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
        0xc7, 0x83, 0xec, 0x15, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    };
    assert(extractCpuHaltStateOffset(kMismatch, sizeof(kMismatch)) == 0U);

    // Negative: unaligned or out-of-range offsets, short/null buffer -> must return 0
    static const uint8_t kUnalignedOrOor[] = {
        0xc7, 0x83, 0xe9, 0x15, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
        0xc7, 0x83, 0xe9, 0x15, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
        0xc7, 0x83, 0x20, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
        0xc7, 0x83, 0x20, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
        0xc7, 0x83, 0x04, 0x50, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
        0xc7, 0x83, 0x04, 0x50, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    };
    assert(extractCpuHaltStateOffset(kUnalignedOrOor, sizeof(kUnalignedOrOor)) == 0U);
    assert(extractCpuHaltStateOffset(nullptr, 64U) == 0U);
    assert(extractCpuHaltStateOffset(kTahoePmCPUHalt, 10U) == 0U);

    std::printf("PASS: testExtractCpuHaltStateOffset\n");
}

static void testFchS0i3Residency() {
    // 48 MHz clock: 48,000,000 ticks = 1,000,000 us
    assert(computeFchS0i3ResidencyUs(1000U, 0U, 48001000U, 0U) == 1000000ULL);
    // 64-bit high-word rollover (2^32 ticks = 4,294,967,296 ticks -> / 48 = 89,478,485 us)
    assert(computeFchS0i3ResidencyUs(0xFFFFFF00U, 1U, 0x00000000U, 2U) == 5ULL);
    assert(computeFchS0i3ResidencyUs(0U, 1U, 0U, 2U) == (0x100000000ULL / 48ULL));
    // exit <= entry -> 0
    assert(computeFchS0i3ResidencyUs(500U, 0U, 500U, 0U) == 0ULL);
    assert(computeFchS0i3ResidencyUs(500U, 0U, 100U, 0U) == 0ULL);
    // All-ones MMIO failure -> 0
    assert(computeFchS0i3ResidencyUs(0xFFFFFFFFU, 0xFFFFFFFFU, 100U, 0U) == 0ULL);
    assert(computeFchS0i3ResidencyUs(100U, 0U, 0xFFFFFFFFU, 0xFFFFFFFFU) == 0ULL);
    std::printf("PASS: testFchS0i3Residency\n");
}

static void testSelectLps0DsmRevisionAndKbdBacklight() {
    // FA507XV SSDT_22: AMD UUID returns 0x03 at rev 0 and 0x3F (fn 2..5 enabled!) at rev 2.
    const Lps0RevSelection amdSel = selectLps0DsmRevision(0x03U, 0x3FU, (1U << kAmdFnEntry));
    assert(amdSel.rev == 2U && amdSel.mask == 0x3FU);

    // MSFT UUID returns 0x1F9 at rev 0 and rev 2 -> keep rev 0.
    const Lps0RevSelection msftSel = selectLps0DsmRevision(0x1F9U, 0x1F9U, (1U << kMsftFnEntry));
    assert(msftSel.rev == 0U && msftSel.mask == 0x1F9U);

    // Fallback to rev 0 if rev 2 does not expose requiredFnBit.
    const Lps0RevSelection fallbackSel = selectLps0DsmRevision(0x03U, 0x00U, (1U << kAmdFnEntry));
    assert(fallbackSel.rev == 0U && fallbackSel.mask == 0x03U);

    // ATKD 0x00050021 keyboard backlight suspend/restore logic
    const KbdBacklightSuspendPlan kbdOn = computeKbdBacklightSuspend(0x00010082U);
    assert(kbdOn.shouldTurnOff && kbdOn.restoreLevel == 0x82U);

    const KbdBacklightSuspendPlan kbdOff = computeKbdBacklightSuspend(0x00010080U);
    assert(!kbdOff.shouldTurnOff && kbdOff.restoreLevel == 0U);

    assert(!computeKbdBacklightSuspend(0xFFFFFFFEU).shouldTurnOff);
    assert(!computeKbdBacklightSuspend(0xFFFFFFFFU).shouldTurnOff);
    std::printf("PASS: testSelectLps0DsmRevisionAndKbdBacklight\n");
}

static void testUnboundPciD3FilterAndPmcsr() {
    // Known unbound FA507XV Phoenix + AD107 audio endpoints are placed in D3hot.
    assert(shouldPutUnboundPciInD3(0x118000U, kVendorAMD, kDevPhoenixIpu, false, true));       // 67:00.1 IPU
    assert(shouldPutUnboundPciInD3(0x0C0340U, kVendorAMD, kDevPhoenixUsb4Nhi, false, true));   // 68:00.5 USB4 NHI
    assert(shouldPutUnboundPciInD3(0x048000U, kVendorAMD, kDevPhoenixAcp, false, true));       // 66:00.5 ACP
    assert(shouldPutUnboundPciInD3(0x108000U, kVendorAMD, kDevPhoenixCcp, false, true));       // 66:00.2 CCP
    assert(shouldPutUnboundPciInD3(0x130000U, kVendorAMD, kDevPhoenixDummy, false, true));     // 67/68:00.0 Dummy Func
    assert(shouldPutUnboundPciInD3(0x040300U, kVendorAMD, kDevPhoenixAzalia, false, true));    // 66:00.6 Ryzen HD Audio
    assert(shouldPutUnboundPciInD3(0x040300U, kVendorAMDGraphics, kDevPhoenixHdmiAudio, false, true)); // 66:00.1 HDMI Audio
    // 01:00.1 AD107 HDMI Audio shares a slot with NVRM RTX 4060 -> opt-in only!
    assert(!shouldPutUnboundPciInD3(0x040300U, kVendorNVIDIA, kDevNvidiaAd107Audio, false, true));
    assert(shouldPutUnboundPciInD3(0x040300U, kVendorNVIDIA, kDevNvidiaAd107Audio, false, true, false, true));
    assert(!shouldPutUnboundPciInD3(0x040300U, kVendorNVIDIA, kDevNvidiaAd107Audio, true, true, false, true));

    // Radeon 780M iGPU (1002:15bf) is ONLY included when opt-in allowUnboundIgfx=true & unbound
    assert(!shouldPutUnboundPciInD3(0x030000U, kVendorAMDGraphics, kDevPhoenixIgfx, false, true, false));
    assert(shouldPutUnboundPciInD3(0x030000U, kVendorAMDGraphics, kDevPhoenixIgfx, false, true, true));
    assert(!shouldPutUnboundPciInD3(0x030000U, kVendorAMDGraphics, kDevPhoenixIgfx, true, true, true));

    // Devices that MUST be skipped:
    assert(!shouldPutUnboundPciInD3(0x118000U, kVendorAMD, 0x9999U, false, true)); // Unknown endpoint
    assert(!shouldPutUnboundPciInD3(0x118000U, kVendorNVIDIA, 0x9999U, false, true)); // Unrecognized NVIDIA ID
    assert(!shouldPutUnboundPciInD3(0x030000U, kVendorNVIDIA, 0x28E0U, false, true, true)); // NVIDIA RTX 4060
    assert(!shouldPutUnboundPciInD3(0x060400U, kVendorAMD, 0x14EDU, false, true)); // PCIe GPP bridge
    assert(!shouldPutUnboundPciInD3(0x080600U, kVendorAMD, 0x14E9U, false, true)); // IOMMU
    assert(!shouldPutUnboundPciInD3(0x050000U, kVendorAMD, 0x14F0U, false, true)); // Memory
    assert(!shouldPutUnboundPciInD3(0x060000U, kVendorAMD, 0x14EAU, false, true)); // Phoenix Dummy Host
    assert(!shouldPutUnboundPciInD3(0x0C0330U, kVendorAMD, 0x15B9U, true, true));  // Bound XHC0 (hasClient=true)
    assert(!shouldPutUnboundPciInD3(0x118000U, kVendorAMD, 0x1502U, false, false));// Missing PM cap
    assert(!shouldPutUnboundPciInD3(0x118000U, 0xFFFFU, 0xFFFFU, false, true));    // Unpopulated bus read

    // PMCSR D3hot + W1C PME_Status & restore checks
    assert(computeD3HotPmcsr(0x0108U) == 0x800BU); // Clears PME_En (0x100), sets D3hot (3), sets PME_Sts (0x8000)
    assert(computeRestorePmcsr(0x8100U) == 0x0100U); // Restores D0 + PME_En without writing W1C bit 15
    assert(computeRestorePmcsr(0x0008U) == 0x0008U);
    assert(computePmcsrForState(0x8102U, 0U) == 0x0100U); // D3hot must return through D0
    assert(computePmcsrForState(0x8102U, 1U) == 0x0101U); // D1 restored only after D0 recovery
    assert(computePmcsrForState(0x8102U, 2U) == 0x0102U); // D2 restored only after D0 recovery
    assert(computeRestorePmcsr(0x81FFU) == 0x01FFU); // Original D3hot/PME settings restored
    assert(kMsftFnTurnOnDisplay == 9U);
    std::printf("PASS: testUnboundPciD3FilterAndPmcsr\n");
}

static void testFreeTraceSlotsAndTestWake() {
    uint8_t cmos[128] {};
    std::memset(cmos, 0x40U, sizeof(cmos)); // Simulate firmware-owned bytes (e.g. 0x88 == 0x40)
    char buf[48] {};
    assert(formatFreeTraceSlots(cmos, buf, sizeof(buf)) == 0U);
    assert(buf[0] == '\0');

    cmos[0x00] = 0x00U; // 0x80 free
    cmos[0x08] = 0x40U; // 0x88 occupied
    cmos[0x1C] = 0xA0U; // 0x9c own marker
    cmos[0x7F] = 0x00U; // 0xff free
    assert(formatFreeTraceSlots(cmos, buf, sizeof(buf), 2U) == 3U);
    assert(std::strcmp(buf, "0x80 0x9c") == 0);
    assert(formatFreeTraceSlots(cmos, buf, sizeof(buf), 8U) == 3U);
    assert(std::strcmp(buf, "0x80 0x9c 0xff") == 0);
    assert(formatFreeTraceSlots(nullptr, buf, sizeof(buf)) == 0U);

    char tiny[6] {};
    assert(formatFreeTraceSlots(cmos, tiny, sizeof(tiny), 8U) == 3U);
    assert(std::strcmp(tiny, "0x80") == 0);

    // Opt-in Stage 1 PM_TMR self-exit timeout checks
    assert(clampTestWakeMs(0U) == 0U);
    assert(clampTestWakeMs(3000U) == 3000U);
    assert(clampTestWakeMs(999999U) == kMaxTestWakeMs);
    assert(!shouldTriggerTestWake(100000000ULL, 0U)); // Disabled by default!
    const uint64_t oneSecTicks = kPmTmrFreqHz;
    assert(!shouldTriggerTestWake(oneSecTicks - 1ULL, 1000U));
    assert(shouldTriggerTestWake(oneSecTicks, 1000U));
    assert(shouldTriggerTestWake(60ULL * kPmTmrFreqHz, 999999U)); // Clamped at 60s

    // AMD MWAITX EBX timer slice math (P0 TSC cycles)
    assert(clampTscFreqHz(0ULL) == kDefaultTscFreqHz);
    assert(clampTscFreqHz(100000000ULL) == kDefaultTscFreqHz);
    assert(clampTscFreqHz(99999999999ULL) == kDefaultTscFreqHz);
    assert(clampTscFreqHz(3992000000ULL) == 3992000000ULL);
    assert(computeMwaitxSliceEbx(4000000000ULL, 50U) == 200000000U);
    assert(computeMwaitxSliceEbx(4000000000ULL, 0U) == 4000000U);
    assert(computeMwaitxSliceEbx(8000000000ULL, 1000U) == 0xFFFFFFFFU); // Saturated cleanly
    std::printf("PASS: testFreeTraceSlotsAndTestWake\n");
}

static void testShouldPromoteFullWake() {
    WakeStatus none {};
    assert(!shouldPromoteFullWake(none, false, false, true));
    assert(shouldPromoteFullWake(none, true, false, true));   // testWake promotes
    assert(!shouldPromoteFullWake(none, true, false, false)); // amds0ix_userinput=0 suppresses

    WakeStatus rtcOnly {};
    rtcOnly.pm1Wake = kPm1RtcSts;
    assert(!shouldPromoteFullWake(rtcOnly, false, false, true)); // RTC stays DarkWake

    WakeStatus pwrBtn {};
    pwrBtn.pm1Wake = kPm1PwrBtnSts;
    assert(shouldPromoteFullWake(pwrBtn, false, true, true));

    WakeStatus gpio0 {};
    gpio0.gpioWake = kGpioWakeSrcPin0;
    assert(shouldPromoteFullWake(gpio0, false, true, true));

    WakeStatus gpe {};
    gpe.gpeWake = (1U << 4);
    assert(shouldPromoteFullWake(gpe, false, true, true));

    WakeStatus irr {};
    irr.irrWake = 0x55000001U;
    assert(shouldPromoteFullWake(irr, false, false, true));  // non-strict promotes
    assert(!shouldPromoteFullWake(irr, false, true, true));  // strictWake blocks IRR promotion

    // Tahoe IOPlatformWakeAction synchronous IOPMrootDomain["Wake Type"] = "User" gate
    assert(shouldPublishWakeTypeUser(kPmSleepTypeDeepIdle, false, true, none, true, false, true));
    assert(shouldPublishWakeTypeUser(kPmSleepTypeDeepIdle, false, true, irr, false, false, true));
    assert(!shouldPublishWakeTypeUser(3U, false, true, pwrBtn, false, false, true));   // non-Deep-Idle
    assert(!shouldPublishWakeTypeUser(kPmSleepTypeDeepIdle, true, true, pwrBtn, false, false, true)); // already set
    assert(!shouldPublishWakeTypeUser(kPmSleepTypeDeepIdle, false, false, pwrBtn, false, false, true)); // lid closed
    assert(!shouldPublishWakeTypeUser(kPmSleepTypeDeepIdle, false, true, rtcOnly, false, false, true)); // RTC stays dark
    assert(!shouldPublishWakeTypeUser(kPmSleepTypeDeepIdle, false, true, pwrBtn, false, false, false)); // userinput=0
    std::printf("PASS: testShouldPromoteFullWake\n");
}

static void testNvidiaGpuPmAndFlrHelpers() {
    // CF8 Type 1 PCI config address encoding (01:00.0 reg 0x60 / 0x64)
    assert(makePciCfgAddr(0x01U, 0x00U, 0x00U, 0x00U) == 0x80010000U);
    assert(makePciCfgAddr(0x01U, 0x00U, 0x01U, 0x64U) == 0x80010164U);
    assert(makePciCfgAddr(0x01U, 0x00U, 0x00U, 0x66U) == 0x80010064U); // 4-byte aligned

    // NVIDIA GPU PCI device matching (10de:28e0 display vs 10de:22be audio vs AMD iGPU)
    assert(isNvidiaGpuPciDevice(0x030000U, kVendorNVIDIA));
    assert(isNvidiaGpuPciDevice(0x030200U, kVendorNVIDIA));
    assert(!isNvidiaGpuPciDevice(0x040300U, kVendorNVIDIA));
    assert(!isNvidiaGpuPciDevice(0x030000U, kVendorAMDGraphics));

    // Mode parser & names
    assert(parseNvGpuPmMode(nullptr) == NvGpuPmMode::Off);
    assert(parseNvGpuPmMode("") == NvGpuPmMode::Off);
    assert(parseNvGpuPmMode("0") == NvGpuPmMode::Off);
    assert(parseNvGpuPmMode("off") == NvGpuPmMode::Off);
    assert(parseNvGpuPmMode("1") == NvGpuPmMode::D3Hot);
    assert(parseNvGpuPmMode("d3hot") == NvGpuPmMode::D3Hot);
    assert(parseNvGpuPmMode("2") == NvGpuPmMode::D3HotFlr);
    assert(parseNvGpuPmMode("flr") == NvGpuPmMode::D3HotFlr);
    assert(parseNvGpuPmMode("d3hot+flr") == NvGpuPmMode::D3HotFlr);
    assert(parseNvGpuPmMode("3") == NvGpuPmMode::Perst);
    assert(parseNvGpuPmMode("perst") == NvGpuPmMode::Perst);
    assert(parseNvGpuPmMode("d3hot+perst") == NvGpuPmMode::Perst);
    assert(parseNvGpuPmMode("bogus") == NvGpuPmMode::Off);
    assert(std::strcmp(nvGpuPmModeName(NvGpuPmMode::Off), "off") == 0);
    assert(std::strcmp(nvGpuPmModeName(NvGpuPmMode::D3Hot), "d3hot") == 0);
    assert(std::strcmp(nvGpuPmModeName(NvGpuPmMode::D3HotFlr), "flr") == 0);
    assert(std::strcmp(nvGpuPmModeName(NvGpuPmMode::Perst), "perst") == 0);

    // Phoenix GPP0 PERST# (GPIO 40) + PME_Turn_Off + L0 link helpers
    assert(kAmdGpioPin40Off == 0x05A0U);
    assert(kAmdGpioPin154Off == 0x0768U);
    assert(isPhoenixGpp0RootPort(kVendorAMD, kDevPhoenixGpp0, 0U, 1U, 1U));
    assert(!isPhoenixGpp0RootPort(kVendorAMD, kDevPhoenixGpp0, 0U, 1U, 2U));
    assert(!isPhoenixGpp0RootPort(0x8086U, kDevPhoenixGpp0, 0U, 1U, 1U));
    assert(isAmdGpioPerstSafeToPulse(0x00C10000U));
    assert(!isAmdGpioPerstSafeToPulse(0x00800000U)); // PIN_STS=0 -> refuse
    assert(!isAmdGpioPerstSafeToPulse(0xFFFFFFFFU));
    assert(!isAmdGpioPerstSafeToPulse(0x00000000U));
    assert(computeAmdGpioOutputVal(0x00C10040U, false) == 0x00810040U);
    assert(computeAmdGpioOutputVal(0x00810040U, true) == 0x00C10040U);
    assert(computePmeTurnOffBase(0xAAFF03FFU, 1U, 1U) == 0xAA0900FFU);
    assert(isPcieLinkUpL0(0x2001U, 0x00000010U));  // Gen1 + DLLLA + L0
    assert(isPcieLinkUpL0(0x2004U, 0x12340010U));  // Gen4 + DLLLA + L0
    assert(!isPcieLinkUpL0(0x0004U, 0x00000010U)); // DLLLA=0
    assert(!isPcieLinkUpL0(0x2000U, 0x00000010U)); // speed=0
    assert(!isPcieLinkUpL0(0x2004U, 0x0000001FU)); // L23_READY != L0

    // FLR capability, Bus Master clear, DevCtl FLR trigger, and post-reset VID readiness
    assert(isPciFlrSupported(kPciExpDevCapFlr));
    assert(!isPciFlrSupported(0x00000000U));
    assert(clearPciCmdBusMaster(0x0407U) == 0x0403U);
    assert(computeFlrDevCtl(0x2810U) == 0xA810U);
    assert(isPciVendorReadyAfterReset(kVendorNVIDIA, kVendorNVIDIA));
    assert(!isPciVendorReadyAfterReset(0xFFFFU, kVendorNVIDIA));
    assert(!isPciVendorReadyAfterReset(kPciVendorCrs, kVendorNVIDIA));
    assert(!isPciVendorReadyAfterReset(0x0000U, kVendorNVIDIA));
    std::printf("PASS: testNvidiaGpuPmAndFlrHelpers\n");
}

int main() {
    testFadtAndSmuMetricsOffsets();
    testUuidWireOrder();
    testLps0ExitSequence();
    testSupportedPmcAndS0ixPrerequisites();
    testComputePmcMmioPhysAndDramPhys();
    testRemapAcpiSleepState();
    testIrrDeltaAndBagSafeWakeEval();
    testFormatSmuBlockers();
    testIdleEscalation();
    testWakeIoapicRteAndCmosTrace();
    testExtractCpuHaltStateOffset();
    testFchS0i3Residency();
    testSelectLps0DsmRevisionAndKbdBacklight();
    testUnboundPciD3FilterAndPmcsr();
    testFreeTraceSlotsAndTestWake();
    testShouldPromoteFullWake();
    testNvidiaGpuPmAndFlrHelpers();
    std::printf("ALL AMDS0IX CORE TESTS PASSED\n");
    return 0;
}
