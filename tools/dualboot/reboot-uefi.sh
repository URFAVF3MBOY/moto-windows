#!/system/bin/sh
printf 'MWBOOT:UEFI:ONCE' > /dev/pmsg0 || { echo "cannot write /dev/pmsg0 (need root)"; exit 1; }
sync
reboot
