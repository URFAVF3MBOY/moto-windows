DefinitionBlock ("SSDT_Ufs.aml", "SSDT", 2, "MOTO  ", "MWUFS   ", 1)
{
    Scope (\_SB)
    {
        Device (UFS0)
        {
            Name (_HID, "MWUF0001")
            Name (_UID, 0)
            Name (_CLS, Package (3) { 0x01, 0x09, 0x01 })
            Name (_CCA, 0)
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x112B0000, 0x00008000)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 425 }
            })

            Device (DEV0)
            {
                Method (_ADR) { Return (8) }
                Method (_RMV) { Return (0) }
            }
        }
    }
}
