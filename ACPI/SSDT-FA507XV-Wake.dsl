/*
 * SSDT-FA507XV-Wake.dsl for ASUS TUF Gaming A15 FA507XV
 *
 * Adds Apple S0 wake GPE declarations (PRW0 = { GPE 0x04, S3 }) on \_SB.LID0
 * and \_SB.PWRB under Darwin so AppleACPIPlatform publishes acpi-wake-s0-gpe
 * and arms EC GPE 0x04 during Deep Idle / S0ix sleep.
 */
DefinitionBlock ("", "SSDT", 2, "AMDS0X", "FA507WAK", 0x00000001)
{
    External (\_SB_.LID0, DeviceObj)
    External (\_SB_.PWRB, DeviceObj)

    Scope (\_SB.LID0)
    {
        If (_OSI ("Darwin"))
        {
            Name (PRW0, Package (0x02)
            {
                0x04,
                0x03
            })
        }
    }

    Scope (\_SB.PWRB)
    {
        If (_OSI ("Darwin"))
        {
            Name (PRW0, Package (0x02)
            {
                0x04,
                0x03
            })
        }
    }
}
