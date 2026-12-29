# AMDS0ixSleep — AMD Phoenix S0ix (`s2idle`) + EC Sleep & Reliable Wake for macOS

[![CI Build & Test](https://github.com/cauvang32/AMDS0ixSleep/actions/workflows/ci.yml/badge.svg)](https://github.com/cauvang32/AMDS0ixSleep/actions/workflows/ci.yml)

Brings Linux-style **S0ix (`s2idle` / Modern Standby)** — including **Embedded Controller (EC) low-power sleep**, **SMU hardware S0i3 residency + blocker telemetry (`SMU_MSG_LOG_DUMP_DATA`)**, and **bag-safe wake filtering** — to macOS Tahoe on S0ix-only AMD Ryzen laptops (built and verified for **ASUS TUF Gaming A15 FA507XV**, Ryzen 9 7940H `1022:14e8` + RTX 4060 Mobile), along with a **Linux-safe `SSDT-ALIBFix.aml`** so booting Linux via OpenCore never breaks `amdgpu` SMU.

---

## Components & Features (`v1.6.6`)

1. **`ACPI/SSDT-S0ix.aml` (`\_SB.LPS0` + `\_GPE.LXEN`)**
   - Exposes `\_SB.LPS0 -> One` and `\_GPE.LXEN -> One` under `_OSI ("Darwin")` so `AppleACPIPlatformExpert::initPlatformPowerManagement` enables `IOPMDeepIdleSupported` (`fSupportsDeepIdle = 1`), calls `enableWakeGPEMethods()`, and routes sleep without BIOS `_S3_`.
2. **`ACPI/SSDT-FA507XV-Wake.aml` (`_PRW` + `PRW0` Wake GPE)**
   - Exposes Darwin-only `_PRW` and `PRW0` methods returning `Package (2) { 0x04, 0x03 }` on `\_SB.LID0` and `\_SB.PWRB` so `AppleACPIPlatformExpert::initDevicePowerManagement` passes its `_PRW` gate, publishes `acpi-wake-gpe` + `acpi-wake-s0-gpe`, and arms EC `GPE 0x04` during S0ix sleep. For other OSes, the first package element is an empty nested package; Linux's ACPI parser rejects it as a GPE descriptor and does not register GPE `0x04`. This is checked against upstream Linux `drivers/acpi/scan.c`, which requires a valid integer or device/GPE reference in that element. If you boot Linux through OpenCore, a harmless `Unable to extract wakeup power resources` message may appear in `dmesg`; booting Ubuntu directly from the UEFI boot menu bypasses OpenCore ACPI injection altogether.
3. **`ACPI/SSDT-ALIBFix.aml` (Linux-safe fix)**
   - Guards `\_SB.ALIB` with `If (_OSI ("Darwin")) { Return (Zero) } Else { Return (\_SB.XLIB (Arg0, Arg1)) }` so Linux `amdgpu` SMU works normally when booted via OpenCore.
4. **`XhciNudge/` (`XhciNudge.kext` v1.3.1)**
   - Reconstructed from `local.XhciNudge` with proper `kmod_info_t`, `CAPLENGTH + 0x04` (`USBSTS.HCHalted`) MMIO offset, synchronous `registerPrioritySleepWakeInterest()`, and **`kIOMessageSystemWillPowerOn` early resume** with a 25 ms rapid D3->D0 controller rescan for 2 seconds after wake.
5. **`AMDS0ixSleep/` (`AMDS0ixSleep.kext` v1.6.6 — Lilu Plugin)**
   - **What's New in `v1.6.6` (Opt-In Bounded `GPP0` `PERST#` + DXIO Link-Cycle Mode `amds0ix_nvgpu_pm=perst`):**
     - **Direct Bounded `GPP0` L2/L3 + DXIO + FCH GPIO 40 `PERST#` Fundamental Reset (`amds0ix_nvgpu_pm=perst`, default `off`):** Offline ACPI audit of FA507XV BIOS `.314` (`SSDT_4` `PG00`) revealed a firmware bug in `PON()` (`If (M009(PWOK) == Zero) Return (Zero)` + unbounded `While (M009(PWOK) == Zero)`), making stock `PG00._OFF`/`_ON` unsafe. `v1.6.6` implements the safe `GC6I`/`GC6O` (`DL23`/`L23D` + `REST` GPIO 40 `PERST#`) sequence directly in C++ with strict timeouts — never touching `PWEN`/`PWOK` and bypassing `SSDT-ALIBFix` / `ABR0._INI` via direct SMN (`0x0C9109C8` DXIO mailbox + `0x11140280`/`0x11140294` `GPP0` LC registers + `00:00.0` `0x84` `PME_Turn_Off`) — and publishes `NvGpuRpFound`, `NvGpuRpIsGpp0`, `NvGpuPerstGpioBoot`, `NvGpuPwokGpioBoot`, `NvGpuPerstDone`, `NvGpuPerstWaitMs`, `NvGpuDxioDownOk`, `NvGpuDxioUpOk`, and `NvGpuLcBefore/Sleep/Wake` synchronously before `NVRM::gpuResume()`.
   - **Previous `v1.6.5` (Synchronous Pre-Driver Wake Telemetry & Opt-In NVIDIA dGPU `D3hot`/`FLR` S0ix Bridge):**
     - **Synchronous `AMDS0ixTelemetry` + `wake1..5` Publish Inside `IOPlatformWakeAction`:** Hardware testing of `v1.6.4` (`01bd`) confirmed AMD `MWAITX` self-wake (`2.613 s`) and direct `Sleep -> FullWake` (`Wake Type = User`, `Display is turned on`), followed by a hard freeze right after `NVRM::setPowerState(1)` started (`MachineState=27`, `nvrm-pm="suspended"`) — before the `+100 ms` deferred telemetry timer ran. `v1.6.5` publishes `AMDS0ixTelemetry`, `wake1..5`, and CMOS `0xAF` synchronously inside `finishS0ixWakeActions()` (before downstream drivers resume), keeping only GPIO `_EVT` and fallback `reportUserInput()` deferred.
     - **Opt-In Direct CF8/CFC NVIDIA dGPU S0ix Power/Reset (`amds0ix_nvgpu_pm=off|d3hot|flr`, default `off`):** `01bd` `IOPCIFamily` traces showed `GFX0` (`01:00.0` RTX 4060 `AD107`) stayed in `D0` (`PMCSR=0`) across the entire S0ix sleep while `NVRM::gpuSuspend()` unloaded GSP-RM expecting an S3 D3/reset transition. `v1.6.5` discovers the discrete NVIDIA GPU + sibling HDMI audio at boot and uses direct interrupt-safe `CF8`/`CFC` access (bypassing `IOPCIFamily`'s `kConfigOpPaused` shadow state) to publish read-only `NvGpu*` telemetry by default, or optionally transition `01:00.0` + `01:00.1` to `D3hot` during sleep (`amds0ix_nvgpu_pm=d3hot`) and/or issue a PCIe Base Spec §6.6.2 Function Level Reset (`amds0ix_nvgpu_pm=flr`) on wake before `IOPCIFamily::restoreDeviceState()` and `NVRM::pciRestoreAfterWake()` run.
   - **Previous `v1.6.4` (Direct `FullWake`, Native Zen `MWAITX` Self-Wake & `AMDI0030` Polarity/IOAPIC Fix):**
     - **Synchronous `"Wake Type" = "User"` in `IOPlatformWakeAction` (`xnu-12377` / Tahoe):** Decompressed `01b7` showed `reportUserInput()` ran too late and macOS stayed in `DarkWake` (`user:0 dark:1`). `v1.6.4` checks `IOPMSystemSleepType == 7` (Deep Idle), live `PNP0C0D._LID` state, and unset `"Wake Type"` right inside `onPlatformWakeAction()` — before `IOPMrootDomain::powerChangeDone(SLEEP_STATE)` evaluates `darkWakeExit` — promoting directly to `FullWake` (display ON) while keeping closed-lid and RTC-only wakes dark. (`reportUserInput()` remains as a fallback when `Wake Type` was not published; `amds0ix_userinput=0` isolates both.)
     - **Native AMD `MONITORX`/`MWAITX` (`ECX = 0x3`) Self-Waking Stage 1 Timer + `FADT.Flags` (`TMR_VAL_EXT`):** Detects `CPUID 0x80000001 ECX[29]` and calibrates P0 TSC frequency against `PM_TMR` so opt-in `amds0ix_test_ms` sleeps in 50 ms `MWAITX` timed slices and self-exits reliably with **zero dependency on `PM1_EN.TMR_EN` or IOAPIC**. Extends `AcpiFadtLayout` to offset `0x70` (`flags`) and publishes `PmTmr32Bit`, `FadtFlags`, `MwaitxAvail`, `TscFreqHz`, and `MwaitxUsed`. (`amds0ix_test_ms` stays strictly `0` = OFF by default for bag safety.)
     - **`AMDI0030` Pin 0 Active-Low Polarity + IOAPIC IRQ 7 Level/Active-Low (`0xA000`):** Preserves Active-Low polarity (`EdgeLow`, `0x200`) instead of clobbering FA507XV's live `GpioPin0Boot = 0x08150b00` (`Level/Active-Low`, `PIN_STS=1`) to `EdgeHigh`, and forces Level-Triggered + Active-Low (`bits 15 & 13 = 0xA000`) on IOAPIC `IRQ 7` when left at `AppleAPICInterruptController`'s reset default (`0x00010047`).
     - **Earlier Telemetry Publish (`+100 ms`) & `wake4:` RTE Line:** Flushes `0xAF` and `wake1:`..`wake4:` syslogs at `+100 ms` post-wake so even rapid power cuts preserve complete `SCI`/`IRQ 7`/`Pin 0`/`Pin 54` and `Wake Type` diagnostics.
   - **Previous `v1.6.3` (Deferred `DarkWake → FullWake` Promotion & Split Wake Logs):**
     - **Deferred `GPIO._EVT` & `IOPMrootDomain::reportUserInput()` (+600 ms & +2000 ms):** Calling `reportUserInput()` (`IODisplayWrangler::activityTickle`) synchronously inside `IOPlatformWakeAction` ran before `resume_cluster_powerdown_locked` and before `IOPMrootDomain` entered `DarkWake`, leaving the display off in `DarkWake` after `Deep Idle` resume. `v1.6.3` defers both `evalGpioEvt()` and `reportUserInput()` to post-wake `thread_call` timers (+600 ms and +2000 ms), promotes `DarkWake → FullWake` for physical button/GPIO/GPE/test/non-strict wakes while keeping RTC-only wakes in `DarkWake`, and adds `amds0ix_userinput=0` isolation plus `UserInputEnabled`/`UserInputCalls` telemetry.
     - **Non-Truncated Split Wake Syslogs (`wake1:` / `wake2:` / `wake3:`):** Splits the 43-argument wake summary into three short `<160`-char `SYSLOG` lines so macOS Tahoe `os_log` / `tracev3` persists complete S0i3 residency, wake-source, AP-resume, and blocker data without truncation.
   - **Previous `v1.6.2` (Diagnostics & Safety Isolation):**
     - **Read-Only Free CMOS Trace Scan (`0x80..0xFF`):** Whenever `amds0ix_trace` or `amds0ixdbg=1` is set, scans extended CMOS `0x80..0xFF` without writing any byte and logs/publishes `TraceFreeCount` + `TraceFreeSlots` (including when a requested slot is refused, e.g., `0x88 == 0x40` on FA507XV).
     - **Gated `10de:22be` (`01:00.1` RTX 4060 HDMI Audio) D3hot:** Now disabled by default and gated behind opt-in `amds0ix_d3nvaudio=1` so it cannot race `NVRM` (`01:00.0`) during sleep entry.
     - **Opt-In Stage 1 Self-Exit (`amds0ix_test_ms=<1..60000>`) & Isolation Telemetry:** Adds a monotonic `PM_TMR` self-exit timeout inside `runBspS0ixHalt()` (strictly `0` = OFF by default for bag safety), plus `LastTestWake`, `D3NvAudioEnabled`, `KbdBlEnabled`, `EcDrainEnabled`, `Pc6Enabled`, `HpetFixEnabled`, `TestMs`, and `IdleMode` telemetry keys.
   - **Previous `v1.6.1` (Tahoe KernelCollection Disassembly Fixes + PR #2):**
     - **Fixed Critical AP Wake IPI Vector (`0xD7` instead of `0xDE`) & Native `gXnuPm.pmSendIPI`:** Disassembly of live macOS Tahoe `BootKernelExtensions.kc` proved `_lapic_interrupt_base = 0xD0` and `pmDispatch->pmIPIHandler` sits at slot **`7` (`0xD7`)**, not `14` (`0xDE`). `v1.6.1` fixes `kDefaultLapicPmVec = 0xD7U` (`kLapicPmVecOffset = 0x07U`), prefers XNU's `pmCallBacks_t::pmSendIPI` (offset `0x88`, `_lapic_send_ipi(cpu, 7)`), and adds compile-time `static_assert` ABI guards for every `pmDispatch_t` / `pmCallBacks_t` slot touched.
     - **Always-On Lilu `_pmCPUHalt` Fallback & Safe `exitHaltToOff()`:** Keeps `hookPmCPUHalt` routed as a pass-through when `gPmRegistered == true`, preventing an unhooked race if another PM kext claims `_pmDispatch` or `AMDS0ixPlatformAction::stop()` unregisters it. `amdPmExitHaltToOff()` now stores `kWakeOff` (`0xDEAD0FF0U`) and sends the PM wake IPI so halted APs exit `inb`/`mwait` into `cli; hlt`.
     - **`AMDI0030` Pre-Sleep `EOI_MASK` Pulse, `WAKE_INT_STATUS_REG0/1` Snapshots & Simultaneous `_EVT`:** Pulses `WAKE_INT_MASTER_REG` (`0xFED815FC` bit 29) after arming Pin 0/54 and before `SMU_MSG_OS_HINT(1)` to clear stale firmware/VoodooGPIOAMD IRQ 7 latches, snapshots `WAKE_INT_STATUS_REG0/1` before and during sleep, dispatches both Pin 0 and Pin 54 `_EVT` independently (fixes `else if` drop), and extracts shared `finishS0ixWakeActions()` so the `hookSleepPlatform` fallback also runs `_EVT` and `reportUserInput()`.
     - **`ATKD` (`PNP0C14` + `_UID=ATK`) Match & Telemetry Hardening:** Matches live FA507XV `\_SB_.ATKD` directly (in addition to `ATK0100`/`ATKD`), derives `Version` from `xStringify(MODULE_VERSION)`, and publishes `LapicPmVec`, `PmSendIpiReady`, `BspFallbackHalts`, `GpioWakeSts0/1Before/During`, `KbdBlDstsRaw`, and `KbdBlTurnedOff`.
   - **Previous `v1.6.0` (6 Root-Cause Hardware & XNU Fixes for FA507XV):**
     - **Native XNU `pmKextRegister(102)` Fast 64-Bit AP Resume:** Registers XNU's native PM dispatch callbacks (`pmCPUHalt`, `exitHalt`, `exitHaltToOff`, `pmIPIHandler`) while keeping `MachineIdle = nullptr`. All 15 Zen 4 secondary CPUs remain in 64-bit long mode during sleep and resume in microseconds via `amdPmExitHalt` (`kWakeGo` + PM wake IPI `0xD7`) straight into `_i386_init_slave_fast` instead of falling back to real-mode `INIT-SIPI-SIPI` `_intel_startCPU` (`call _halt_cpu`). (`amds0ix_pmreg=0` restores the Lilu `_pmCPUHalt` hook fallback.)
     - **Complete `AMDI0030` GPIO Pin 0 & Pin 54 S0i3 Wake + W1C + `EOI_MASK` + `_EVT` / `FullWake`:** On FA507XV, both `PWRB` and `LID0` wake via `AMDI0030` GPIO Pin 0 (`Edge, ActiveHigh`, `_EVT(0)` notifies both) and `MP2C`/`PWRB` via Pin 54 (`Edge, ActiveLow`), which `VoodooGPIOAMD` clears at boot (`& 0xFFFF07FF`). Arms Pin 0 and Pin 54 with exact trigger polarity, W1C-clears latched status (`orig | 0x30000000`), pulses `WAKE_INT_MASTER_REG` (`0xFED815FC` bit 29 `EOI_MASK`) before sleep and on exit so level `IRQ 7` de-asserts cleanly, evaluates `\_SB.GPIO._EVT`, and calls `IOPMrootDomain::reportUserInput()` so macOS promotes `DarkWake -> FullWake` and turns the display on.
     - **`PEP._DSM` AMD UUID Revision `2` (`0x3F`) + ASUS `ATKD` Keyboard Backlight Toggle:** Probes AMD LPS0 `_DSM` at revision `2` (`0x3F` instead of rev `0`'s `0x03`) so FA507XV executes AMD functions `2..5` (`Entry`/`Exit`/`DisplayOff`/`DisplayOn`), and suspends/restores the ASUS keyboard backlight cleanly via `\_SB.ATKD.WMNB` (`DSTS`/`DEVS` `0x00050021`). If `AsusBridge.kext` (`org.asuscontrol.driver.AsusBridge`) ever contends on `ATKD.WMNB`, pass `amds0ix_kbdbl=0` to isolate.
     - **AMD Phoenix Hardware Halt Hygiene:** Drains pending EC `0x66` `SCI_EVT` queries before halt (`amds0ix_ec_drain`), flushes `PM_TMR` (`0x808`) after `0x414`/`0x415`, asserts `PC6En` (MSR `0xC0010292` bit 32, `amds0ix_pc6`), clears stopped HPET standing matches (`0xFED00000`, `amds0ix_hpet_fix`), W1C-clears `PM1_STS.RTC_STS` before restoring `PM1_EN`, and expands `D3hot` cleanup for driverless `1022:14ec`, `1022:15e3`, and `10de:22be` (plus opt-in `amds0ix_d3igpu=1` for `1002:15bf` Radeon 780M with full PCI header restore).
   - **Important Notes During Sleep Bring-Up on FA507XV:**
     - **Stop `asusctld` before testing sleep:** `org.asuscontrol.daemon` (`/usr/local/bin/asusctld`) polls `DEVS 0x00120075` hundreds of times per second including during sleep entry. Unload it (`launchctl bootout gui/$(id -u)/org.asuscontrol.daemon`) during S0ix testing.
     - **Zero-hard-reset self-wake verification:** Boot with `amds0ixdbg=1` first to read a free slot from `TraceFreeSlots` (on FA507XV `0x88` is firmware-owned `0x40`), then test `amds0ix_trace=0xNN amds0ix_tmr_wake=1 amds0ix_test_ms=3000` before testing manual Power Button / Lid wake; remove `amds0ix_tmr_wake=1`, `amds0ix_test_ms`, and `amds0ix_trace` before normal use or bag transport.
     - **NullMoth `NVRM.kext` isolation:** If the kernel resumes cleanly (fans/keyboard/SSH come back) while the internal eDP stays black on RTX 4060, add `-nvrmnopm` temporarily to confirm whether NullMoth's eDP resume needs isolation.
   - **In `v1.5.1` (PR #1 Hardening + `v1.5.0` Linux `s2idle`/`amd_pmc` Parity):**
     - Matches upstream Linux `soc15_ip_blk` IP names/bit positions; telemetry reports all 22 entries, including VPE bit 21, while Linux's Phoenix `num_ips=21` iteration omits that final entry. This exposes real `FA507XV` blockers such as `IPU`, `USB4_0`, `USB4_1`, `USB3_4`, `DF`, and `VDD`. It also adds direct **FCH SSC 48 MHz hardware S0i3 residency** readback (`FchS0i3ResidencyUs` at `0xFED81130`) plus `IODelay(2000)` before reading SMU `gArgReg`.
     - Transitions only the known FA507XV Phoenix IPU (`1022:1502`), USB4 NHI (`1022:1668`), ACP (`1022:15e2`), CCP (`1022:15c7`), and HDMI audio (`1002:1640`) functions to `D3hot` when driverless. Unknown PCI devices are left alone; on wake each transitioned function returns through `D0`, waits the required 10 ms, then restores its original `D1`/`D2` state if applicable.
     - Refuses to remap sleep to S0 or use the custom CPU halt path until its ACPI/PMC hooks, wake-source registers, and required platform resources are ready; unknown AMD PMC root IDs are not mapped. Strix Point (`1022:1507`) uses the Linux-confirmed `0x938` SMU message register.
     - Matches Linux `drivers/acpi/x86/s2idle.c` & `processor_idle.c`: dual-UUID (`AMD` + `MSFT`) LPS0 `_DSM` with `TurnOnDisplay` (`fn 9`), `wbinvd` before BSP C3 entry, and removal of Intel-only `pmTmr` stalls on AMD.
   - **In `v1.4.2`:** Reads the live BSP LAPIC ID directly inside `_pmCPUHalt(3)` (fixes IOAPIC `SCI` + `GPIO IRQ 7` routing to dead APs), and dynamically resolves `_pmCPUHalt`'s `cpu_halt_state` offset so offline APs park in AMD C3/CC6 instead of C1 `HLT` (`ApC3Parked` telemetry).
   - **In `v1.4.1`:** Fixes `AppleACPIPlatformExpert::initDevicePowerManagement` skipping `PRW0` when `_PRW` is absent (declares both `_PRW` and `PRW0` on `\_SB.LID0` & `\_SB.PWRB`), and refreshes `AMDS0ixTelemetry` immediately in `AMDS0ixPlatformAction::start()`.
   - **Sleep State Routing:** Remaps sleep types `1, 2, 3, 7` from `S3` to `S0` (`_acpi_idle_kernel`, 64-bit long mode without real-mode BIOS S3 FACS wake vector) while keeping S4/S5 shutdown untouched.
   - **Deadlock-Free EC Modern Standby Control (`AMDS0ixPlatformAction`):** Evaluates `\_SB_.PEP_` (`AMDI0009`) LPS0 `_DSM` Display Off/On and Entry/Exit inside XNU's `IOPlatformSleepAction` / `IOPlatformWakeAction` (while all 16 CPUs are online and `AppleACPIEC` is alive) instead of inside `sleepPlatform()`, and publishes telemetry 500 ms post-wake.
   - **IOAPIC Wake Routing (`SCI` + AMD `GPIO IRQ 7`):** Ensures `FADT.sciInterrupt` and `pinctrl_amd` (`IRQ 7`) IOAPIC redirection entries with valid vectors (`0x20..0xEF`) are unmasked and routed to BSP during `_pmCPUHalt(3)` and restored cleanly on exit.
   - **Opt-In Persistent Stage Trace (`amds0ix_trace=0xNN`):** Writes stage markers (`0xA0..0xAF`) to a verified-empty extended CMOS slot (`0x80..0xFF`) so any hard-reset hang can be diagnosed on the next boot (`0xA0=boot`, `0xA1=sleep_action`, `0xA2=d3_entered`, `0xA3=dsm_disp_off`, `0xA4=dsm_entered`, `0xA5=sleep_platform`, `0xA6=halt_enter`, `0xA7=smu_log_start`, `0xA8=smu_os_hint_1`, `0xA9=idle_first_wake`, `0xAA=wake_loop_exit`, `0xAB=smu_os_hint_0`, `0xAC=sleep_platform_exit`, `0xAD=wake_action`, `0xAE=dsm_exited`, `0xAF=published`).
   - **SMU Hardware S0i3 Telemetry (ported from Linux `amd_pmc`):**
     - Reads Phoenix PMC `idlemask` (`0x0D14`, `0x0F14` on Strix) before/after sleep.
     - Queries `SMU_MSG_LOG_GETDRAM_ADDR_LO/HI` (`0x05`/`0x04`) and `SMU_MSG_GET_SUP_CONSTRAINTS` (`0x09`), resets/starts logging (`0x07`/`0x06`) before sleep, and flushes `struct smu_metrics` (`0x250` bytes via `SMU_MSG_LOG_DUMP_DATA = 0x08`) on wake.
     - Publishes `S0i3LastStatus`, `S0i3LastTimeUs`, `IdlemaskBefore/After`, IOAPIC/DSM masks, and human-readable IP-block blockers (`DISPLAY`, `GFX`, `NBIO`, `USB3_0`, `USB4_0`, etc.) to `syslog` and `IOPMrootDomain` (`AMDS0ixTelemetry`).
   - **Backpack-Safe Wake Filtering:**
     - Masks PM1 RTC DarkWake alarms (`PM1_EN` bit 10) by default (`amds0ix_rtc_wake=0`) so scheduled timers cannot silently wake the laptop inside a bag.
     - Optional `amds0ix_strict_wake=1` ignores stray PCI/USB/APIC interrupts and wakes **only** on physical Power Button (`PM1`) or Lid/EC (`GPE0` bit 4).

---

## Prebuilt Downloads via GitHub Actions CI/CD

Download the `x86_64` compiled artifact (`FA507XV-AMDS0ixSleep-x86_64`) from the GitHub **Actions** tab or via CLI:
```bash
gh run download --repo cauvang32/AMDS0ixSleep -n FA507XV-AMDS0ixSleep-x86_64 -D ./dist
```

The pull-request workflow builds both kexts on an Intel macOS runner and runs the Mach-O checks and host-side sleep/wake simulations. GitHub-hosted CI cannot suspend or resume the FA507XV itself; a passing CI run does **not** establish reliable hardware sleep, wake-source behavior, thermal safety, or S0i3 residency. Use the hardware checklist below before relying on sleep.

The Linux comparison references are upstream [`drivers/acpi/x86/s2idle.c`](https://github.com/torvalds/linux/blob/master/drivers/acpi/x86/s2idle.c), [`drivers/platform/x86/amd/pmc/pmc.c`](https://github.com/torvalds/linux/blob/master/drivers/platform/x86/amd/pmc/pmc.c), [`drivers/platform/x86/amd/pmc/pmc.h`](https://github.com/torvalds/linux/blob/master/drivers/platform/x86/amd/pmc/pmc.h), PCI power-up handling in [`drivers/pci/pci.c`](https://github.com/torvalds/linux/blob/master/drivers/pci/pci.c), and [AMD Zen debugging guidance](https://docs.kernel.org/arch/x86/amd-debugging.html). XNU Tahoe's [`acpi_idle_kernel()`](https://github.com/apple-oss-distributions/xnu/blob/xnu-12377.1.9/osfmk/i386/acpi.c) calls `pmCPUHalt(PM_HALT_SLEEP)` and expects the secondary CPUs to have been offlined first; XNU's [`pmCPUHalt()`](https://github.com/apple-oss-distributions/xnu/blob/xnu-12377.1.9/osfmk/i386/pmCPU.c) dispatches to the installed CPU power-management implementation. This kext replaces that halt hook with AMD-specific behavior, so the source confirms the interception point but does not prove the CPU/APIC/firmware sequence safe on a physical Hackintosh. The similar [S0ixStandby project](https://github.com/labrouss/S0ixStandby) documents its implementation as Intel-only; it is useful for XNU and PCIe comparisons, not evidence that AMD sleep works.

### Combining with third-party graphics drivers

This is a platform-specific CPU/ACPI/PMC sleep path, not a generic sleep fix bundled with an AMD or NVIDIA graphics driver. A graphics driver that boots and renders does not by itself provide the device quiesce and resume sequence required by system sleep; this kext deliberately does not force bound graphics devices into D3.

[NullMoth's NVIDIA driver](https://github.com/nullmoth/nvidia-macos-driver) focuses on GPU boot/render; its [sleep/wake notes](https://github.com/nullmoth/nvidia-macos-driver/blob/main/docs/SLEEP-WAKE.md) describe an S3 path tested on an RTX 5050 with MacPro7,1 on macOS 15.8.1, which is not evidence of compatibility with AMD Phoenix S0ix on this laptop. Separately, [NullArc](https://github.com/luuumi-dev/nullarc) marks system sleep/wake as in progress; the [Firebat U6C DSDT](https://github.com/luuumi-dev/nullarc/blob/main/hardware/dumps/firebat_u6c/acpi/DSDT.dsl#L6936) gets the lid wake package from `GPRW(0x0E, 0x03)`, while this kext's EC-wake arm path and FA507XV wake SSDT hardcode GPE `0x04`. The sleep loop detects any pending GPE, but that does not configure the target firmware's `_PRW` or enable the correct wake source. NullArc's [known-issues document](https://github.com/luuumi-dev/nullarc/blob/main/KNOWN_ISSUES.md#b-08-сон-и-поведение-при-закрытии-крышки-sleep--clamshell--darkwake) also says the Firebat has no working S3 and relies on S0ix/S4. Do not reuse the FA507XV wake SSDT on the Firebat without reconciling it with that machine's firmware.

There is also an ACPI table collision to avoid when combining with NullArc: both its [`SSDT-ALIB.dsl`](https://github.com/luuumi-dev/nullarc/blob/main/hardware/acpi/SSDT-ALIB.dsl) and this repository's `SSDT-ALIBFix.dsl` define `\_SB.ALIB` after the firmware method is renamed to `XLIB`. NullArc returns zero for Darwin function `0x0C` and forwards other calls to `XLIB`; this repository returns zero for every Darwin call. Install one compatible definition or deliberately merge the behavior; do not load both independently.

To build manually on macOS (Xcode CLT + `MacKernelSDK`, no 1 GB KDK needed):
```bash
cd XhciNudge && chmod +x build.sh && ./build.sh
cd ../AMDS0ixSleep && chmod +x build.sh && ./build.sh
```

---

## No-USB Safe Installation & 3-Tier Rollback Plan (Ubuntu + OpenCore `OCESP`)

- **Tier 1 — Bootloader Kill-Switch:** At the OpenCore picker, press Space / edit boot-args and add **`-amds0ixoff`** to disable `AMDS0ixSleep.kext` completely.
- **Tier 2 — Separate Ubuntu UEFI Recovery:** Ubuntu (`nvme0n1p1`) is untouched and completely separate from `OCESP` (`nvme1n1p2`). Press **`ESC`** at the ASUS logo → pick **`ubuntu`**.
- **Tier 3 — One-Command Atomic Restore:** [install-to-ocesp.sh](scripts/install-to-ocesp.sh) saves `OCESP/EFI/OC-PRISTINE-BACKUP` (never overwritten) and `~/FA507XV-Hackintosh/ocesp-backups/<ts>/OC`, and validates `config.plist` with `ocvalidate.linux`. From Ubuntu, roll back at any time via:
  ```bash
  sudo ./scripts/rollback-ocesp.sh
  ```

### Staged Install onto `OCESP` from Ubuntu
```bash
# Recommended: kext + Darwin-only SSDT-S0ix.aml + SSDT-FA507XV-Wake.aml (keeps your working XhciNudge/ALIB)
sudo ./scripts/install-to-ocesp.sh --stage ssdt --dist ./dist

# Minimal-surface fallback ONLY: installs AMDS0ixSleep.kext and REMOVES SSDT-S0ix.aml & SSDT-FA507XV-Wake.aml!
# Note: --stage kext is the script's default when --stage is omitted, so ALWAYS pass --stage ssdt for S0ix testing.
sudo ./scripts/install-to-ocesp.sh --stage kext --dist ./dist
```

---

## Troubleshooting: Fan/LEDs Stay On or the Screen Stays Black

Treat a warm chassis or fans that keep running during a sleep test as a failed low-power test. Do not put the laptop in a bag, repeat long tests, or assume a delayed lid/keyboard wake means sleep is healthy. Stop testing and use the documented rollback if the machine becomes hot or unreliable. The `-amds0ixoff` boot argument disables the kext hooks but does not remove ACPI tables already added by OpenCore.

After a short desk test and wake, capture the following before another sleep:

```bash
date
pmset -g log | tail -n 100
pmset -g assertions
ioreg -rd1 -c IOPMrootDomain | awk '/"AMDS0ixTelemetry"/{f=1} f{print; d+=gsub(/\{/,"{")-gsub(/\}/,"}"); if(d<=0) exit}'
/usr/bin/log show --style compact --last 15m --predicate 'eventMessage CONTAINS "amds0ix" OR eventMessage CONTAINS "AMDS0ix" OR eventMessage CONTAINS "XhciNudge"'
```

Use the evidence to distinguish these cases:

- **Low-power entry failed or is unverified:** `S0i3LastStatus` is false (when present), `FchS0i3ResidencyUs` is near zero, or residency is far shorter than the measured sleep interval. First check `PmcMapped`, `MetricsMapped`, and `FchSscMapped`; absent telemetry is inconclusive. Then check `LastBlockers`, `IdlemaskBefore/After`, `Lps0EnterOkMask`, and the sleep summary. The LPS0 mask records successful ACPI method evaluation; it does not prove firmware entered S0i3.
- **The system woke, but the panel stayed black:** nonzero `LastWakePm1`, `LastWakeGpe`, or `LastWakeGpio` alongside a completed wake action indicates a wake path ran. If S0i3 residency is also close to the sleep interval, investigate display/GPU resume separately from wake-source configuration. The optional `-nvrmnopm` test is relevant only when NullMoth's NVIDIA driver is installed; it is not a general sleep fix.
- **Wake source is still unclear:** collect the full telemetry and logs rather than changing GPE numbers or enabling diagnostic timer wake. A correct `_PRW`/GPE on a different laptop cannot be inferred from this FA507XV SSDT.

Linux is useful as a reference for ACPI LPS0 sequencing, AMD PMC SMU logging, blocker metrics, and wake-source diagnosis ([Linux `s2idle.c`](https://github.com/torvalds/linux/blob/master/drivers/acpi/x86/s2idle.c), [`amd/pmc/pmc.c`](https://github.com/torvalds/linux/blob/master/drivers/platform/x86/amd/pmc/pmc.c), and [AMD Zen debugging guidance](https://docs.kernel.org/arch/x86/amd-debugging.html)). It does not validate this macOS kext's custom XNU CPU/APIC halt and resume path. The CI simulator likewise cannot establish real-hardware sleep, thermal safety, wake reliability, or panel resume.

---

## Backpack-Safety Verification Checklist (Run Before Putting in a Bag!)

**NEVER place the sleeping laptop inside a closed bag until ALL checks pass on your desk:**

> **Note:** Never run bare `ioreg -l` on this laptop (can freeze); always target `-rd1 -c IOPMrootDomain`. In `zsh`, always invoke `/usr/bin/log show` (`log` is a `zsh` builtin).

1. **Disable macOS DarkWake / Power Nap / Proximity Wake:**
   ```bash
   sudo pmset -a disablesleep 0 hibernatemode 0 standby 0 autopoweroff 0 powernap 0 proximitywake 0 tcpkeepalive 0 womp 0 ttyskeepawake 0
   ```
2. **Test sleep on your desk (`pmset sleepnow`) for 10+ minutes** with the lid closed, then open lid / press Power to wake.
3. **Inspect Hardware S0i3 Residency & Blockers immediately after waking:**
   ```bash
   ioreg -rd1 -c IOPMrootDomain | awk '/"AMDS0ixTelemetry"/{f=1} f{print; d+=gsub(/\{/,"{")-gsub(/\}/,"}"); if(d<=0) exit}'
   /usr/bin/log show --predicate 'eventMessage CONTAINS "amds0ix" OR eventMessage CONTAINS "AMDS0ix" OR eventMessage CONTAINS "XhciNudge"' --last 15m
   ```
   Confirm:
   - **`S0i3LastStatus = Yes`** (NOT `No` — if `No`, look at `LastBlockers` to see which IP block, e.g. `USB3_0` or `DISPLAY`, prevented S0i3!)
   - **`S0i3LastTimeUs`** is close to your actual sleep duration (`>= 80%` of sleep time) and **`LastSpinAbort = No`**
   - Fans & keyboard backlight turned completely OFF while sleeping, and chassis remained cool after 10 minutes closed on your desk
4. **Lock down wake sources for bag transport** (once you confirm Power Button + Lid wake reliably): add **`amds0ix_strict_wake=1`** to OpenCore `boot-args` so spurious USB/Wi-Fi/BT interrupts cannot wake the machine inside your bag; only physical Power Button (`PM1`) or EC/Lid (`GPE 0x4`) will wake it.

---

## Boot-Args Reference

| Boot-arg | Default | Effect |
| :--- | :---: | :--- |
| `-amds0ixoff` | off | **Emergency kill-switch** — disables `AMDS0ixSleep.kext` hooks |
| `amds0ixdbg=1` | off | Enables verbose `AMDS0ix:` low-level sleep/wake loop `kprintf` logs |
| `amds0ix_strict_wake=1` | `0` | **Bag-safe lock** — ignore device IRQs (`IRR`); wake ONLY on Power Button (`PM1`/GPIO0) or Lid/EC |
| `amds0ix_rtc_wake=1` | `0` | Allow ACPI RTC DarkWake alarms (disabled by default for bag safety) |
| `amds0ix_tmr_wake=1` | `0` | Opt-in diagnostic ~2.34s `PM1_EN.TMR_EN` auto-wake (keep `0` for normal/bag use) |
| `amds0ix_test_ms=<1..60000>` | `0` | Opt-in Stage 1 `PM_TMR` self-exit timeout in ms inside `runBspS0ixHalt()` (keep `0` for normal/bag use) |
| `amds0ix_nometrics=1` | `0` | Disable SMU DRAM S0i3 residency / blocker readback |
| `amds0ix_mode=c3\|c2\|mwait` | `c3` | Select deep idle entry (`0x415` C3, `0x414` C2, or `MWAIT ECX=1`) |
| `amds0ix_ec_wake=0` | `1` | Disable `GPE 0x4` (`EC0`/Lid) wake (Power Button only) |
| `amds0ix_gpio_wake=0` | `1` | Disable `AMDI0030` GPIO Pin 0 + `IRQ 7` wake arming during halt |
| `amds0ix_apc3=0` | `1` | Disable AMD C3/CC6 parking of offline AP cores during S0ix sleep |
| `amds0ix_d3unbound=0` | `1` | Disable `D3hot` power transition of driverless PCIe endpoints (`IPU`, `USB4`, `ACP`) during sleep |
| `amds0ix_d3nvaudio=1` | `0` | Opt-in `D3hot` for driverless `10de:22be` (`01:00.1` RTX 4060 HDMI Audio; off by default to avoid racing `NVRM`) |
| `amds0ix_nvgpu_pm=off\|d3hot\|flr\|perst` | `off` | Opt-in direct CF8/CFC/SMN/GPIO NVIDIA dGPU S0ix power management (`d3hot`, `flr`, or `perst` = `GPP0` L2/L3 + DXIO + FCH GPIO 40 `PERST#` reset without cutting `PWEN`; `off` = read-only telemetry) |
| `amds0ix_userinput=0` | `1` | Disable deferred post-wake `IOPMrootDomain::reportUserInput()` (`DarkWake → FullWake` display promotion) |
| `amds0ix_trace=0xNN` | off (`0`) | Opt-in extended CMOS (`0x80..0xFF`) stage markers (`0xA0..0xAF`) across resets; pick an unused slot from `TraceFreeSlots` (`0x88` is firmware-owned on FA507XV) |
| `amds0ix_pmreg=0` | `1` | Disable `pmKextRegister(102)` fast AP resume and fall back to Lilu `_pmCPUHalt` hook |
| `amds0ix_kbdbl=0` | `1` | Disable `ATKD` (`0x00050021`) keyboard backlight suspend/restore |
| `amds0ix_ec_drain=0` | `1` | Disable draining pending EC `0x66` `SCI_EVT` queries before BSP halt |
| `amds0ix_pc6=0` | `1` | Disable asserting AMD MSR `0xC0010292` bit 32 (`PC6En`) before C3/CC6 halt |
| `amds0ix_hpet_fix=0` | `1` | Disable clearing stopped HPET comparator standing matches (`0xFED00000`) |
| `amds0ix_d3igpu=1` | `0` | Opt-in transition of driverless Radeon 780M (`1002:15bf`) to `D3hot` during sleep |
| `amds0ix_nolps0=1` | `0` | Skip `\_SB_.PEP_` LPS0 `_DSM` calls |
| `amds0ix_nopmc=1` | `0` | Skip AMD PMC mailbox calls |
| `xhcinudge=0` | `1` | Disable `XhciNudge.kext` timer (`xhcinudge=<ms>` sets interval) |
