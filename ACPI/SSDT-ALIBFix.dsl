/*
 * Linux-safe SSDT-ALIBFix.dsl for ASUS TUF Gaming A15 FA507XV
 *
 * OpenCore renames firmware AmdTable ALIB -> XLIB (Find: 14425D414C4942).
 * In macOS (_OSI ("Darwin")), ALIB returns Zero because the firmware ALIB
 * blocks on macOS boot/sleep paths. In Linux and Windows (!Darwin),
 * calls are forwarded to \_SB.XLIB (Arg0, Arg1) so amdgpu SMU works normally.
 */
DefinitionBlock ("", "SSDT", 2, "NULMTH", "ALIBFIX ", 0x00000002)
{
    External (_SB_.XLIB, MethodObj)

    Scope (\_SB)
    {
        Method (ALIB, 2, NotSerialized)
        {
            If (_OSI ("Darwin"))
            {
                Return (Zero)
            }
            Else
            {
                Return (\_SB.XLIB (Arg0, Arg1))
            }
        }
    }
}
