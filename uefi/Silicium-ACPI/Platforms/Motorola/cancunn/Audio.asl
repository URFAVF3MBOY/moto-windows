DefinitionBlock ("SSDT_Audio.aml", "SSDT", 2, "MOTO  ", "MWAUDIO ", 1)
{
    Scope (\_SB)
    {
        Device (AUD0)
        {
            Name (_HID, "MWAU0001")
            Name (_UID, 0)
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x11050000, 0x00002000)
            })
        }
    }
}
