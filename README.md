# AMDS0ixSleep — AMD Phoenix S0ix (`s2idle`) + EC Sleep & Reliable Wake for macOS

[![CI Build & Test](https://github.com/cauvang32/AMDS0ixSleep/actions/workflows/ci.yml/badge.svg)](https://github.com/cauvang32/AMDS0ixSleep/actions/workflows/ci.yml)

Brings Linux-style **S0ix (`s2idle` / Modern Standby)** — including **Embedded Controller (EC) low-power sleep** and **reliable interrupt-driven wake** — to macOS Tahoe on S0ix-only AMD Ryzen laptops (built and verified for **ASUS TUF Gaming A15 FA507XV**, Ryzen 9 7940H `1022:14e8` + RTX 4060 Mobile), along with a **Linux-safe `SSDT-ALIBFix.aml`** so booting Linux via OpenCore never breaks `amdgpu` SMU.

---

## Components & Why Each Exists

1. **`ACPI/SSDT-S0ix.aml` (`\_SB.LPS0`)**
   - Exposes `\_SB.LPS0 -> One` under `_OSI ("Darwin")` so `AppleACPIPlatformExpert::initPlatformPowerManagement` enables `IOPMDeepIdleSupported` (`fSupportsDeepIdle = 1`) and lets XNU sleep without BIOS `_S3_`.
2. **`ACPI/SSDT-ALIBFix.aml` (Linux-safe fix)**
   - Guards `\_SB.ALIB` with `If (_OSI ("Darwin")) { Return (Zero) } Else { Return (\_SB.XLIB (Arg0, Arg1)) }` so Linux `amdgpu` SMU works normally when booted via OpenCore.
3. **`XhciNudge/` (`XhciNudge.kext` v1.1.0)**
   - Reconstructed from `local.XhciNudge` with a synchronous `registerPrioritySleepWakeInterest()` handler so the 1 ms LAPIC IPI timer cleanly pauses during sleep (`thread_call_cancel_wait`) and resumes 50 ms after wake.
4. **`AMDS0ixSleep/` (`AMDS0ixSleep.kext` v1.0.0 — Lilu Plugin)**
   - Hooks `AppleACPIPlatformExpert::getSystemStateForSleepType`: remaps sleep types `1, 2, 3, 7` from `S3` to `S0` (`_acpi_idle_kernel`, 64-bit long mode without real-mode BIOS S3 FACS wake vector) while keeping S4/S5 untouched.
   - Hooks `AppleACPIPlatformExpert::sleepPlatform`: evaluates `\_SB_.PEP_` (`AMDI0009`) LPS0 `_DSM` Display Off/On and Entry/Exit callbacks (detecting MSFT `11e00d56-...` vs AMD `e3f32452-...` bitmasks dynamically) so the ASUS EC enters standby and wakes LEDs/fans cleanly.
   - Hooks XNU `_pmCPUHalt(3)` with interrupts masked (`IF = 0`): arms `PM1_EN` (`PWRBTN_EN`) & `GPE0_EN` (`GPE 0x4` EC0/Lid), clears residual `GPE0_STS` from `lps0Enter()`, sends `SMU_MSG_OS_HINT(1)` to the Phoenix PMC MMIO (`SMN 0x13b102e8/0x13b102ec + 0x10000`), halts BSP in ACPI `C3` (`inb(0x415)` + `inl(0x808)`) / `C2` (`0x414`) / `MWAIT` (`ECX=1`) with anti-spin escalation until `PM1_STS`, `GPE0`, or external `LAPIC IRR` (`0x20..0xef`) signals wake, sends `SMU_MSG_OS_HINT(0)`, and returns cleanly into `_acpi_idle_kernel` and `AppleACPIEC::resumeFromSystemSleep`.

---

## Prebuilt Downloads via GitHub Actions CI/CD (Zero Local Compiling Needed)

Every push builds and validates both `x86_64` kexts on `macos-15-intel` (`MacKernelSDK` + `Lilu 1.7.3`) and verifies all ACPI tables + C++17 unit tests (`ASan` + `UBSan` + Intel `iasl`) on `ubuntu-latest`.

Download the latest artifact (`FA507XV-AMDS0ixSleep-x86_64`) from the GitHub **Actions** tab or via CLI:
```bash
gh run download --repo cauvang32/AMDS0ixSleep -n FA507XV-AMDS0ixSleep-x86_64 -D ./dist
```

To build manually on macOS instead (Xcode CLT + `MacKernelSDK`, no 1 GB KDK needed):
```bash
cd XhciNudge && chmod +x build.sh && ./build.sh
cd ../AMDS0ixSleep && chmod +x build.sh && ./build.sh
```

---

## No-USB Safe Installation & 3-Tier Rollback Plan (Ubuntu + OpenCore `OCESP`)

Because you have **no USB stick**, always protect your boot chain with these **3 rollback layers** before testing:

- **Layer 1 (Zero-OS Instant Bypass — Bootloader):**
  At the OpenCore picker, press Space / edit boot-args or reset NVRAM and add **`-amds0ixoff`** to disable `AMDS0ixSleep.kext` completely without touching any files.
- **Layer 2 (ASUS UEFI Dual-NVMe Recovery — Ubuntu GRUB):**
  Your Ubuntu EFI (`nvme0n1p1`) lives on a separate drive/partition from OpenCore (`nvme1n1p2`, `OCESP`). Even if OpenCore breaks, press **`ESC`** (or `F8`) at the ASUS logo → select **`ubuntu`** → boot straight into Linux.
- **Layer 3 (One-Command Atomic Restore on `OCESP`):**
  The installer saves an untouched copy at `EFI/OC-PRISTINE-BACKUP` on `OCESP` (never overwritten) plus a timestamped copy on Linux. To roll back cleanly from Ubuntu at any time:
  ```bash
  sudo ./scripts/rollback-ocesp.sh
  ```

### Installing Safely onto `OCESP` from Ubuntu
1. Make sure `./dist/` contains `AMDS0ixSleep.kext`, `XhciNudge.kext`, and `ACPI/{SSDT-S0ix.aml,SSDT-ALIBFix.aml}` (from `gh run download`).
2. Run the automated installer (creates backups, installs kexts/SSDTs, updates `config.plist`, and runs `ocvalidate.linux` with automatic rollback on any error):
   ```bash
   sudo ./scripts/install-to-ocesp.sh --dist ./dist
   ```
3. Reboot into OpenCore → boot **macOS Tahoe**.
4. Align `pmset` for S0ix sleep:
   ```bash
   sudo pmset -a hibernatemode 0 standby 0 autopoweroff 0 proximitywake 0 tcpkeepalive 0
   ```
5. Verify initialization before sleeping:
   ```bash
   ioreg -l -w0 | grep -iE "IOPMDeepIdleSupported|AMDS0ixSleep"
   log show --predicate 'eventMessage CONTAINS "amds0ix" OR eventMessage CONTAINS "XhciNudge"' --last 10m
   ```
6. Test sleep (`pmset sleepnow` or Apple Menu → Sleep), wait ~15–20 seconds (fans/keyboard backlight off = EC in standby), then press Power or open the lid to wake.

---

## Tuning & Kill-Switch Boot-Args

| Boot-arg | Effect |
| :--- | :--- |
| `-amds0ixoff` | Complete kill-switch — disables `AMDS0ixSleep.kext` hooks |
| `amds0ixdbg=1` | Enables verbose `AMDS0ix:` logs (`iters`, `pmTmr`, `pm1`, `gpe`, `irr`, `pmc` response) |
| `amds0ix_mode=c3` | Default deep idle via ACPI C3 I/O port (`0x415`) |
| `amds0ix_mode=c2` | Use shallower ACPI C2 I/O port (`0x414`) |
| `amds0ix_mode=mwait` | Use `MONITOR`/`MWAIT` (`ECX=1`) instead of I/O C-state reads |
| `amds0ix_ec_wake=0` | Do not arm `GPE 0x4` (`EC0`/Lid) as wake source (Power button only) |
| `amds0ix_nolps0=1` | Skip `\_SB_.PEP_` LPS0 `_DSM` calls |
| `amds0ix_nopmc=1` | Skip AMD PMC `SMU_MSG_OS_HINT` mailbox calls |
| `xhcinudge=0` | Disables `XhciNudge.kext` IPI timer (`xhcinudge=<ms>` sets interval) |
