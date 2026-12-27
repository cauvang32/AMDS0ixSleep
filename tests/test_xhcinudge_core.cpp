#include <cassert>
#include <cstdio>

#include "../XhciNudge/XhciNudgeCore.hpp"

using namespace XhciNudgeCore;

static void testOpRegsOffset() {
    assert(parseOpRegsOffset(0x20U, 0x10000ULL) == 0x20U);
    assert(parseOpRegsOffset(0x40U, 0x1000ULL)  == 0x40U);
    assert(parseOpRegsOffset(0xFEU, 0x101ULL)   == 0xFEU);
    // Reject invalid CAPLENGTH and undersized BAR0
    assert(parseOpRegsOffset(0x00U, 0x1000ULL)  == 0x00U);
    assert(parseOpRegsOffset(0xFFU, 0x1000ULL)  == 0x00U);
    assert(parseOpRegsOffset(0x20U, 0x100ULL)   == 0x00U);
    std::printf("PASS: testOpRegsOffset\n");
}

static void testIsXhciRunning() {
    // Active D0 + MemSpace + MSI + !HCHalted
    assert(isXhciRunning(0x1022U, 0x0000U, true, 0x0006U, 0x0001U, 0x00000000U));
    // No PM capability still allowed
    assert(isXhciRunning(0x1022U, 0x0003U, false, 0x0002U, 0x0001U, 0x00000008U));
    // Vendor 0xFFFF (offline)
    assert(!isXhciRunning(0xFFFFU, 0x0000U, true, 0x0006U, 0x0001U, 0x00000000U));
    // D3hot (PMCSR & 3 == 3)
    assert(!isXhciRunning(0x1022U, 0x0003U, true, 0x0006U, 0x0001U, 0x00000000U));
    // Memory Space disabled
    assert(!isXhciRunning(0x1022U, 0x0000U, true, 0x0000U, 0x0001U, 0x00000000U));
    // MSI disabled
    assert(!isXhciRunning(0x1022U, 0x0000U, true, 0x0006U, 0x0000U, 0x00000000U));
    // USBSTS.HCHalted == 1 (critical regression guard against CAPLENGTH+0x04 bug)
    assert(!isXhciRunning(0x1022U, 0x0000U, true, 0x0006U, 0x0001U, 0x00000001U));
    std::printf("PASS: testIsXhciRunning\n");
}

static void testDecodeMsiTarget() {
    uint8_t vec = 0, apic = 0;
    assert(decodeMsiTarget(0xFEE0F000U, 0x0052U, &vec, &apic));
    assert(vec == 0x52U && apic == 0x0FU);
    // Reject non-LAPIC address or low IRQ vector < 0x20
    assert(!decodeMsiTarget(0xFED00000U, 0x0052U, &vec, &apic));
    assert(!decodeMsiTarget(0xFEE00000U, 0x001FU, &vec, &apic));
    std::printf("PASS: testDecodeMsiTarget\n");
}

static void testD3ToD0WakeDeadlockRecoverySim() {
    WakeRescanState st;
    // Steady-state: tick 0 scans, ticks 1..999 do not
    assert(st.shouldRescan(1000U));
    for (int t = 1; t < 1000; ++t) {
        assert(!st.shouldRescan(1000U));
    }
    assert(st.shouldRescan(1000U));

    // Sleep entry -> pause
    st.onWillSleep();
    assert(st.sleeping);

    // WillPowerOn fires BEFORE HasPoweredOn (simulated D3->D0 takes 120 ms)
    assert(st.onWillPowerOn());
    assert(!st.sleeping);

    bool detected = false;
    int  detectedAtMs = -1;
    int  nudgesSent = 0;
    bool targetReady = false;

    for (int ms = 0; ms < 250; ++ms) {
        // Simulated Phoenix xHCI finishes D3->D0 + MSI at ms=120 BEFORE HasPoweredOn!
        const bool ctlRunning = isXhciRunning(
            0x1022U,
            ms >= 120 ? 0x0000U : 0x0003U,
            true,
            0x0006U,
            ms >= 120 ? 0x0001U : 0x0000U,
            ms >= 120 ? 0x00000000U : 0x00000001U);

        if (st.shouldRescan(1000U)) {
            targetReady = ctlRunning;
            if (targetReady && !detected) {
                detected = true;
                detectedAtMs = ms;
            }
        }
        if (targetReady) {
            nudgesSent++;
        }
        // Idempotent HasPoweredOn arriving at ms=200 must NOT double-start or break cadence
        if (ms == 200) {
            assert(!st.onHasPoweredOn());
        }
    }

    assert(detected);
    assert(detectedAtMs >= 120 && detectedAtMs <= 145); // Caught within 25 ms rapid rescan!
    assert(nudgesSent > 100);

    // Fallback path if WillPowerOn were ever skipped: HasPoweredOn alone still resumes
    st.onWillSleep();
    assert(st.onHasPoweredOn());
    assert(!st.sleeping);

    // Aborted sleep path
    st.onWillSleep();
    st.onWillNotSleep();
    assert(!st.sleeping);

    std::printf("PASS: testD3ToD0WakeDeadlockRecoverySim (detected at %d ms)\n", detectedAtMs);
}

int main() {
    testOpRegsOffset();
    testIsXhciRunning();
    testDecodeMsiTarget();
    testD3ToD0WakeDeadlockRecoverySim();
    std::printf("ALL XHCINUDGE CORE + WAKE SIM TESTS PASSED\n");
    return 0;
}
