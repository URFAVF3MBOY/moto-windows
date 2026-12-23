DefinitionBlock ("SSDT_Touch.aml", "SSDT", 2, "MOTO  ", "MWTOUCH ", 1)
{
    Scope (\_SB)
    {
        Device (TCH0)
        {
            Name (_HID, "MWTP0001")
            Name (_UID, 0)
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x11013000, 0x00001000)
                Memory32Fixed (ReadWrite, 0x11DE0000, 0x00001000)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Shared) { 271 }
            })
        }
    }
}
