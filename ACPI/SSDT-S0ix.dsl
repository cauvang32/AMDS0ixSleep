/*
 * SSDT-S0ix.dsl for ASUS TUF Gaming A15 FA507XV (macOS S0ix / Modern Standby)
 *
 * Exposes both \_SB.LPS0 and \_GPE.LXEN returning One under Darwin so
 * AppleACPIPlatformExpert::initPlatformPowerManagement enables
 * IOPMDeepIdleSupported (fSupportsDeepIdle = 1) and calls
 * AppleACPIEventController::enableWakeGPEMethods().
 */
DefinitionBlock ("", "SSDT", 2, "AMDS0X", "S0IX    ", 0x00000002)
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

    Scope (\_GPE)
    {
        Method (LXEN, 0, NotSerialized)
        {
            If (_OSI ("Darwin"))
            {
                Return (One)
            }

            Return (Zero)
        }
    }
}
