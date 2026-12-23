DefinitionBlock ("SSDT_Bluetooth.aml", "SSDT", 2, "MOTO  ", "MWBLUE  ", 1)
{
    Scope (\_SB)
    {
        Device (BTH0)
        {
            Name (_HID, "MWBL0001")
            Name (_UID, 0)
            Name (_CCA, 0)
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x1100C000, 0x00001000)
                Memory32Fixed (ReadWrite, 0x11300C00, 0x00000100)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 470 }
            })
        }
    }
}
