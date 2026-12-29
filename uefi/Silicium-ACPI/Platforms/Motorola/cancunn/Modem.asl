DefinitionBlock ("SSDT_Modem.aml", "SSDT", 2, "MOTO  ", "MWMODEM ", 1)
{
    Scope (\_SB)
    {
        Device (MDM0)
        {
            Name (_HID, "MWMD0001")
            Name (_UID, 0)
            Name (_CCA, 0)
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
        }
    }
}
