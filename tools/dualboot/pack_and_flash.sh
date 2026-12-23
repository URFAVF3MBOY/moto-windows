#!/system/bin/sh
set -e
DIR=${1:-/data/local/tmp/mw}
cd "$DIR"
rm -f dualboot.img
sh pack.sh "$DIR"
dd if=dualboot.img of=/dev/block/by-name/boot_a bs=4194304 conv=fsync 2>&1 | tail -1
sync
sha256sum dualboot.img /dev/block/by-name/boot_a
chmod 644 dualboot.img
