#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "../AMDS0ixSleep/AMDS0ixCore.hpp"

using namespace AMDS0ix;

static void testFadtLayoutOffsets() {
    static_assert(sizeof(AcpiFadtLayout) == 0x60, "FADT slice size");
    assert(offsetof(AcpiFadtLayout, sciInterrupt) == 0x2E);
    assert(offsetof(AcpiFadtLayout, pm1aEventBlock) == 0x38);
    assert(offsetof(AcpiFadtLayout, pm1bEventBlock) == 0x3C);
    assert(offsetof(AcpiFadtLayout, pmTimerBlock) == 0x4C);
    assert(offsetof(AcpiFadtLayout, gpe0Block) == 0x50);
    assert(offsetof(AcpiFadtLayout, pm1EventLength) == 0x58);
    assert(offsetof(AcpiFadtLayout, gpe0BlockLength) == 0x5C);
    std::printf("PASS: testFadtLayoutOffsets\n");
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

static void testComputePmcMmioPhys() {
    // Typical Phoenix SMN values: base 0xfed80000 -> +0x10000 = 0xfed90000
    assert(computePmcMmioPhys(0xFED00001U, 0x00000000U) == 0xFED10000ULL);
    // High 16 bits populated
    assert(computePmcMmioPhys(0x80000000U, 0x00010004U) == 0x000480010000ULL);
    // Zero and 0xFFFFFFFF error cases
    assert(computePmcMmioPhys(0x00000000U, 0x00000000U) == 0ULL);
    assert(computePmcMmioPhys(0x000FFFFFU, 0xFFFF0000U) == 0ULL);
    assert(computePmcMmioPhys(0xFFFFFFFFU, 0xFFFFFFFFU) == 0ULL);
    std::printf("PASS: testComputePmcMmioPhys\n");
}

static void testRemapAcpiSleepState() {
    // Normal sleep states (1, 2, 3, 7) mapped from S3 (3) -> S0 (0)
    assert(remapAcpiSleepState(1U, 3U) == 0U);
    assert(remapAcpiSleepState(2U, 3U) == 0U);
    assert(remapAcpiSleepState(3U, 3U) == 0U);
    assert(remapAcpiSleepState(7U, 3U) == 0U);

    // S4 (4) and S5 (5) must NEVER be remapped
    assert(remapAcpiSleepState(4U, 4U) == 4U);
    assert(remapAcpiSleepState(5U, 4U) == 4U);
    assert(remapAcpiSleepState(6U, 5U) == 5U);
    assert(remapAcpiSleepState(4U, 3U) == 3U);

    // Already S0 stays S0
    assert(remapAcpiSleepState(3U, 0U) == 0U);
    std::printf("PASS: testRemapAcpiSleepState\n");
}

static void testIrrDeltaAndWakeEval() {
    uint32_t snap[7] = {0, 0, 0, 0, 0, 0, 0};
    uint32_t cur[7]  = {0, 0, 0, 0, 0, 0, 0};

    // High LAPIC vectors (0xf0..0xff, upper 16 bits of irr[7]) must be ignored
    cur[6] = 0xFFFF0000U;
    assert(computeIrrDelta(cur, snap) == 0U);

    // External vector 0x29 (bit 9 in IRR[1], cur[0]) must trigger
    cur[0] = (1U << 9);
    const uint32_t delta = computeIrrDelta(cur, snap);
    assert(delta != 0U);
    assert((delta >> 24) == 0x29U);

    // Baseline already having bit 9 set does not trigger repeatedly
    snap[0] = (1U << 9);
    assert(computeIrrDelta(cur, snap) == 0U);

    // WakeStatus checks
    WakeStatus ws0 = evaluateWakeStatus(kPm1TmrSts | kPm1BmSts, 0U, 0U);
    assert(!ws0.shouldWake);

    WakeStatus wsPwr = evaluateWakeStatus(kPm1PwrBtnSts, 0U, 0U);
    assert(wsPwr.shouldWake && wsPwr.pm1Wake == kPm1PwrBtnSts);

    WakeStatus wsGpe = evaluateWakeStatus(0U, (1U << 4), 0U);
    assert(wsGpe.shouldWake && wsGpe.gpeWake == (1U << 4));

    WakeStatus wsIrr = evaluateWakeStatus(0U, 0U, delta);
    assert(wsIrr.shouldWake && wsIrr.irrWake == delta);

    std::printf("PASS: testIrrDeltaAndWakeEval\n");
}

static void testIdleEscalation() {
    // Mode Mwait without IBE falls back to C3
    IdleEscalationState noIbe(IdleMode::Mwait, false);
    assert(noIbe.mode == IdleMode::C3);

    // Mode C3 escalates to MWAIT at 16 fast spins, then aborts at 64
    IdleEscalationState esc(IdleMode::C3, true);
    for (uint32_t i = 1; i < IdleEscalationState::kMwaitThreshold; ++i) {
        assert(esc.recordIteration(10U));
        assert(esc.mode == IdleMode::C3);
    }
    // 16th fast spin switches to MWAIT
    assert(esc.recordIteration(10U));
    assert(esc.mode == IdleMode::Mwait);

    // Long real sleep (>= kPmTmrFastSpinTicks) resets counter
    assert(esc.recordIteration(kPmTmrFastSpinTicks + 100U));
    assert(esc.fastSpins == 0U);

    // 64 consecutive fast spins without break cleanly aborts
    for (uint32_t i = 1; i < IdleEscalationState::kAbortThreshold; ++i) {
        assert(esc.recordIteration(5U));
        assert(!esc.abortedSpin);
    }
    assert(!esc.recordIteration(5U));
    assert(esc.abortedSpin);

    std::printf("PASS: testIdleEscalation\n");
}

int main() {
    testFadtLayoutOffsets();
    testUuidWireOrder();
    testComputePmcMmioPhys();
    testRemapAcpiSleepState();
    testIrrDeltaAndWakeEval();
    testIdleEscalation();
    std::printf("ALL AMDS0IX CORE TESTS PASSED\n");
    return 0;
}
