DefinitionBlock ("SSDT_Sd.aml", "SSDT", 2, "MOTO  ", "MWSD    ", 1)
{
    Scope (\_SB)
    {
        Device (SDC1)
        {
            Name (_HID, "MWSD0001")
            Name (_UID, 0)
            Name (_CCA, 0)
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x11240000, 0x00001000)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 420 }
            })
        }
    }
}
