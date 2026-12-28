/*
 * SSDT-FA507XV-Wake.dsl for ASUS TUF Gaming A15 FA507XV
 *
 * Adds Darwin-only _PRW and PRW0 methods on \_SB.LID0 and \_SB.PWRB.
 * AppleACPIPlatformExpert::initDevicePowerManagement skips PRW0 unless _PRW
 * is present on the ACPI device. The native FA507XV DSDT defines neither.
 * Linux requires an integer or device/GPE reference in the first _PRW element;
 * its empty nested package below is rejected rather than arming GPE 0x04.
 */
DefinitionBlock ("", "SSDT", 2, "AMDS0X", "FA507WAK", 0x00000002)
{
    External (\_SB_.LID0, DeviceObj)
    External (\_SB_.PWRB, DeviceObj)

    Scope (\_SB.LID0)
    {
        Method (_PRW, 0, NotSerialized)
        {
            If (_OSI ("Darwin"))
            {
                Return (Package (0x02)
                {
                    0x04,
                    0x03
                })
            }

            Return (Package (0x02)
            {
                Package (0x00) {},
                0x03
            })
        }

        Method (PRW0, 0, NotSerialized)
        {
            If (_OSI ("Darwin"))
            {
                Return (Package (0x02)
                {
                    0x04,
                    0x03
                })
            }

            Return (Package (0x02)
            {
                Package (0x00) {},
                0x03
            })
        }
    }

    Scope (\_SB.PWRB)
    {
        Method (_PRW, 0, NotSerialized)
        {
            If (_OSI ("Darwin"))
            {
                Return (Package (0x02)
                {
                    0x04,
                    0x03
                })
            }

            Return (Package (0x02)
            {
                Package (0x00) {},
                0x03
            })
        }

        Method (PRW0, 0, NotSerialized)
        {
            If (_OSI ("Darwin"))
            {
                Return (Package (0x02)
                {
                    0x04,
                    0x03
                })
            }

            Return (Package (0x02)
            {
                Package (0x00) {},
                0x03
            })
        }
    }
}
