DefinitionBlock ("SSDT_Battery.aml", "SSDT", 2, "MOTO  ", "MWBAT   ", 1)
{
    Scope (\_SB)
    {
        Device (BAT0)
        {
            Name (_HID, "MWBT0001")
            Name (_UID, 0)
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x11B20000, 0x00001000)
            })
        }
    }
}
