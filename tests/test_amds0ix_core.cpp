#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "../AMDS0ixSleep/AMDS0ixCore.hpp"

using namespace AMDS0ix;

static void testFadtAndSmuMetricsOffsets() {
    static_assert(sizeof(AcpiFadtLayout) == 0x60, "FADT slice size");
    assert(offsetof(AcpiFadtLayout, sciInterrupt) == 0x2E);
    assert(offsetof(AcpiFadtLayout, pm1aEventBlock) == 0x38);
    assert(offsetof(AcpiFadtLayout, pm1bEventBlock) == 0x3C);
    assert(offsetof(AcpiFadtLayout, pmTimerBlock) == 0x4C);
    assert(offsetof(AcpiFadtLayout, gpe0Block) == 0x50);
    assert(offsetof(AcpiFadtLayout, pm1EventLength) == 0x58);
    assert(offsetof(AcpiFadtLayout, gpe0BlockLength) == 0x5C);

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

    std::printf("PASS: testIrrDeltaAndBagSafeWakeEval\n");
}

static void testFormatSmuBlockers() {
    SmuMetricsTable m {};
    char buf[128];

    // No blockers
    assert(formatSmuBlockers(m, 0U, buf, sizeof(buf)) == 0U);
    assert(std::strcmp(buf, "") == 0);

    // DISPLAY (bit 0), USB4_0 (bit 17), plus bit 27 (>24 fallback)
    m.timeConditionNotMetLastUs[0]  = 1250ULL;
    m.timeConditionNotMetLastUs[2]  = 9999ULL; // Not in activeConstraints -> filtered
    m.timeConditionNotMetLastUs[17] = 45000ULL;
    m.timeConditionNotMetLastUs[27] = 77ULL;

    const uint32_t mask = (1U << 0) | (1U << 17) | (1U << 27);
    const uint32_t cnt = formatSmuBlockers(m, mask, buf, sizeof(buf));
    assert(cnt == 3U);
    assert(std::strcmp(buf, "DISPLAY:1250us USB4_0:45000us IP27:77us") == 0);

    // Tiny buffer safe truncation
    char tiny[12];
    const uint32_t cntTiny = formatSmuBlockers(m, mask, tiny, sizeof(tiny));
    assert(cntTiny == 3U);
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
    assert(std::strcmp(traceStageName(kTraceHaltEnter), "halt_enter") == 0);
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

int main() {
    testFadtAndSmuMetricsOffsets();
    testUuidWireOrder();
    testComputePmcMmioPhysAndDramPhys();
    testRemapAcpiSleepState();
    testIrrDeltaAndBagSafeWakeEval();
    testFormatSmuBlockers();
    testIdleEscalation();
    testWakeIoapicRteAndCmosTrace();
    testExtractCpuHaltStateOffset();
    std::printf("ALL AMDS0IX CORE TESTS PASSED\n");
    return 0;
}
