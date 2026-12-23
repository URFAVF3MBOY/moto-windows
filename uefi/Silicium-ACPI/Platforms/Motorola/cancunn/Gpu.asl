DefinitionBlock ("SSDT_Gpu.aml", "SSDT", 2, "MOTO  ", "MWGPU   ", 1)
{
    Scope (\_SB)
    {
        Device (GPU0)
        {
            Name (_HID, "MWGP0001")
            Name (_UID, 0)
            Name (_CCA, 0)
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x13000000, 0x00100000)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 301 }
            })
        }
    }
}
