DefinitionBlock ("SSDT_Buttons.aml", "SSDT", 2, "MOTO  ", "MWBTN   ", 1)
{
    Scope (\_SB)
    {
        Device (BTN0)
        {
            Name (_HID, "MWBN0001")
            Name (_UID, 0)
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x1C00E000, 0x00001000)
                Interrupt (ResourceConsumer, Edge, ActiveHigh, Exclusive) { 142 }
                Interrupt (ResourceConsumer, Level, ActiveHigh, Shared) { 271 }
            })
        }
    }
}
