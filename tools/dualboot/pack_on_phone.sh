#!/system/bin/sh
set -e
DIR=${1:-/data/local/tmp/mw}
MB=/data/adb/magisk/magiskboot
[ -x "$MB" ] || MB=/data/adb/ksu/bin/magiskboot
cd "$DIR"
rm -rf work && mkdir work && cd work
"$MB" unpack -h ../boot_a.img
[ -f kernel ] || { echo "no kernel in boot_a.img"; exit 1; }
cp ../payload kernel
if [ -n "$CMDLINE" ]; then
  sed -i "s|^cmdline=.*|cmdline=$CMDLINE|" header
  grep '^cmdline=' header
fi
"$MB" repack ../boot_a.img ../dualboot.img
cd .. && rm -rf work

mkdir verify && cd verify
"$MB" unpack -h ../dualboot.img >/dev/null 2>&1
if cmp -s kernel ../payload; then echo "VERIFY OK: kernel == payload"; else echo "VERIFY FAILED"; exit 1; fi
grep '^cmdline=' header || true
cd .. && rm -rf verify
ls -l dualboot.img boot_a.img
