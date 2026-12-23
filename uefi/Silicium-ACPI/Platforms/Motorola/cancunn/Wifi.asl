DefinitionBlock ("SSDT_Wifi.aml", "SSDT", 2, "MOTO  ", "MWWIFI  ", 1)
{
    Scope (\_SB)
    {
        Device (WIFI)
        {
            Name (_HID, "MWWF0001")
            Name (_UID, 0)
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x18000000, 0x00100000)
            })
        }
    }
}
