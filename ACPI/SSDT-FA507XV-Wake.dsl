/*
 * SSDT-FA507XV-Wake.dsl for ASUS TUF Gaming A15 FA507XV
 *
 * Adds Apple S0 wake GPE declarations (_PRW and PRW0 = { GPE 0x04, 0x03 }) on
 * \_SB.LID0 and \_SB.PWRB. AppleACPIPlatformExpert::initDevicePowerManagement
 * skips PRW0 unless _PRW is already present on the ACPI device, and the
 * native FA507XV DSDT defines neither on \_SB.LID0 or \_SB.PWRB. Defining both
 * ensures AppleACPIPlatform publishes acpi-wake-gpe + acpi-wake-s0-gpe and
 * arms EC GPE 0x04 during S0ix sleep (ignored by Linux/Windows).
 */
DefinitionBlock ("", "SSDT", 2, "AMDS0X", "FA507WAK", 0x00000002)
{
    External (\_SB_.LID0, DeviceObj)
    External (\_SB_.PWRB, DeviceObj)

    Scope (\_SB.LID0)
    {
        Name (_PRW, Package (0x02)
        {
            0x04,
            0x03
        })
        Name (PRW0, Package (0x02)
        {
            0x04,
            0x03
        })
    }

    Scope (\_SB.PWRB)
    {
        Name (_PRW, Package (0x02)
        {
            0x04,
            0x03
        })
        Name (PRW0, Package (0x02)
        {
            0x04,
            0x03
        })
    }
}
