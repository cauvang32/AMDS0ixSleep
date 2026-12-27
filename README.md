# AMDS0ixSleep — AMD Phoenix S0ix (`s2idle`) + EC Sleep & Reliable Wake for macOS

[![CI Build & Test](https://github.com/cauvang32/AMDS0ixSleep/actions/workflows/ci.yml/badge.svg)](https://github.com/cauvang32/AMDS0ixSleep/actions/workflows/ci.yml)

Brings Linux-style **S0ix (`s2idle` / Modern Standby)** — including **Embedded Controller (EC) low-power sleep**, **SMU hardware S0i3 residency + blocker telemetry (`SMU_MSG_LOG_DUMP_DATA`)**, and **bag-safe wake filtering** — to macOS Tahoe on S0ix-only AMD Ryzen laptops (built and verified for **ASUS TUF Gaming A15 FA507XV**, Ryzen 9 7940H `1022:14e8` + RTX 4060 Mobile), along with a **Linux-safe `SSDT-ALIBFix.aml`** so booting Linux via OpenCore never breaks `amdgpu` SMU.

---

## Components & Features (`v1.5.2`)

1. **`ACPI/SSDT-S0ix.aml` (`\_SB.LPS0` + `\_GPE.LXEN`)**
   - Exposes `\_SB.LPS0 -> One` and `\_GPE.LXEN -> One` under `_OSI ("Darwin")` so `AppleACPIPlatformExpert::initPlatformPowerManagement` enables `IOPMDeepIdleSupported` (`fSupportsDeepIdle = 1`), calls `enableWakeGPEMethods()`, and routes sleep without BIOS `_S3_`.
2. **`ACPI/SSDT-FA507XV-Wake.aml` (`_PRW` + `PRW0` Wake GPE)**
   - Adds `_PRW = Package (2) { 0x04, 0x03 }` and `PRW0 = Package (2) { 0x04, 0x03 }` on `\_SB.LID0` and `\_SB.PWRB` so `AppleACPIPlatformExpert::initDevicePowerManagement` passes its `_PRW` gate, publishes `acpi-wake-gpe` + `acpi-wake-s0-gpe`, and arms EC `GPE 0x04` during S0ix sleep.
3. **`ACPI/SSDT-ALIBFix.aml` (Linux-safe fix)**
   - Guards `\_SB.ALIB` with `If (_OSI ("Darwin")) { Return (Zero) } Else { Return (\_SB.XLIB (Arg0, Arg1)) }` so Linux `amdgpu` SMU works normally when booted via OpenCore.
4. **`XhciNudge/` (`XhciNudge.kext` v1.3.1)**
   - Reconstructed from `local.XhciNudge` with proper `kmod_info_t`, `CAPLENGTH + 0x04` (`USBSTS.HCHalted`) MMIO offset, synchronous `registerPrioritySleepWakeInterest()`, and **`kIOMessageSystemWillPowerOn` early resume** with a 25 ms rapid D3->D0 controller rescan for 2 seconds after wake.
5. **`AMDS0ixSleep/` (`AMDS0ixSleep.kext` v1.5.2 — Lilu Plugin)**
   - **What's New in `v1.5.2` (`AMDI0030` GPIO Pin 0 Wake + Diagnostic Auto-Wake + 16-Stage CMOS Trace):**
     - **AMD GPIO Pin 0 (`AMDI0030`) Physical Power Button (`PWRB`) Wake:** On FA507XV, FADT `ff_pwr_btn` is invalid and `\_SB_.PWRB` wakes via AMD FCH `AMDI0030` GPIO Pin 0 (`0xFED81500` on `IRQ 7`), whereas `VoodooGPIOAMD` only arms I2C client pins. `AMDS0ixSleep` now arms Pin 0 (`IntEn | IntMask | WakeS0i3`), checks `INT_STS`/`WAKE_STS`/`WAKE_INT_STATUS_REG0`, and cleanly restores it on wake (`AmdGpioPresent`, `GpioPin0Before/During`, `LastWakeGpio`).
     - **Opt-In Diagnostic Timer Auto-Wake (`amds0ix_tmr_wake=1`, default `0`):** Arms `PM1_EN.TMR_EN` (~2.34s PM timer rollover) for unattended sleep/wake trace capture without hard resets; strictly disabled (`0`) by default so normal sleep stays bag-safe.
     - **Granular 16-Stage CMOS Trace (`0xA0..0xAF`):** Adds `d3_entered` (`0xA2`), `smu_log_start` (`0xA7`), and `idle_first_wake` (`0xA9`) alongside the existing stages (`0xA0..0xAF`).
     - **Note on `asusctld` / `AsusBridge.kext`:** If `org.asuscontrol.daemon` (`asusctld`) spams `DEVS 0x00120075` EC queries into sleep transitions, unload it (`launchctl bootout gui/$(id -u)/org.asuscontrol.daemon`) during S0ix bring-up tests.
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
# Step 1 (safest): install ONLY AMDS0ixSleep.kext first to verify kext load + PMC/PEP probe
sudo ./scripts/install-to-ocesp.sh --stage kext --dist ./dist

# Step 2 (once Step 1 boots cleanly with USB working): add SSDT-S0ix + SSDT-FA507XV-Wake (recommended; keeps your working XhciNudge/ALIB)
sudo ./scripts/install-to-ocesp.sh --stage ssdt --dist ./dist
```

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
   ioreg -rd1 -c IOPMrootDomain | grep -A 30 AMDS0ixTelemetry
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
| `amds0ix_nometrics=1` | `0` | Disable SMU DRAM S0i3 residency / blocker readback |
| `amds0ix_mode=c3\|c2\|mwait` | `c3` | Select deep idle entry (`0x415` C3, `0x414` C2, or `MWAIT ECX=1`) |
| `amds0ix_ec_wake=0` | `1` | Disable `GPE 0x4` (`EC0`/Lid) wake (Power Button only) |
| `amds0ix_gpio_wake=0` | `1` | Disable `AMDI0030` GPIO Pin 0 + `IRQ 7` wake arming during halt |
| `amds0ix_apc3=0` | `1` | Disable AMD C3/CC6 parking of offline AP cores during S0ix sleep |
| `amds0ix_d3unbound=0` | `1` | Disable `D3hot` power transition of driverless PCIe endpoints (`IPU`, `USB4`, `ACP`) during sleep |
| `amds0ix_trace=0x88` | off (`0`) | Opt-in extended CMOS (`0x80..0xFF`) stage markers (`0xA0..0xAF`) across resets |
| `amds0ix_nolps0=1` | `0` | Skip `\_SB_.PEP_` LPS0 `_DSM` calls |
| `amds0ix_nopmc=1` | `0` | Skip AMD PMC mailbox calls |
| `xhcinudge=0` | `1` | Disable `XhciNudge.kext` timer (`xhcinudge=<ms>` sets interval) |
