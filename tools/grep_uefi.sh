#!/bin/bash
cd ~/moto-uefi/Mu-Silicium/Mu_Basecore/MdeModulePkg/Universal/Acpi/AcpiPlatformDxe
grep -n "return\|Status = \|EFI_ABORTED\|DEBUG" AcpiPlatform.c | head -60
