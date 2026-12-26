/*
 * SSDT-S0ix.dsl for ASUS TUF Gaming A15 FA507XV (macOS S0ix / Modern Standby)
 *
 * Exposes \_SB.LPS0 returning One under Darwin so AppleACPIPlatformExpert::
 * initPlatformPowerManagement enables fSupportsDeepIdle (IOPMDeepIdleSupported)
 * and routes sleep via _acpi_idle_kernel instead of rejecting sleep without _S3_.
 */
DefinitionBlock ("", "SSDT", 2, "AMDS0X", "S0IX    ", 0x00000001)
{
    Scope (\_SB)
    {
        Method (LPS0, 0, NotSerialized)
        {
            If (_OSI ("Darwin"))
            {
                Return (One)
            }

            Return (Zero)
        }
    }
}
