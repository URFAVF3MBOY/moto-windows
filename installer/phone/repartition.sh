#!/system/bin/sh
set -e
D=/data/local/tmp/mw
DISK=/dev/block/sdc
say() { echo "[repartition] $*"; }
die() { echo "[repartition] ABORT: $*"; exit 1; }

GIB=$1; APPLY=0; WIPE=0
for x in "$@"; do [ "$x" = "--apply" ] && APPLY=1; [ "$x" = "--wipe" ] && WIPE=1; done
case "$GIB" in ''|*[!0-9]*) die "usage: repartition.sh <android_gib> [--wipe] [--apply]";; esac
[ "$(id -u)" = 0 ] || die "needs root"
[ -x $D/gptshrink ] && [ -x $D/f2fs_resize ] || die "missing tools in $D (run from the installer, which pushes them)"
[ "$(readlink -f /dev/block/by-name/userdata | sed 's/[0-9]*$//')" = $DISK ] || die "userdata is not on $DISK"

NEW_BLOCKS=$((GIB * 262144))
DM=$(readlink -f /dev/block/mapper/userdata 2>/dev/null || true)
grep -q " /data f2fs " /proc/mounts || die "/data is not a mounted f2fs"
USED_G=$(($(df -k /data | tail -1 | awk '{print $3}') / 1048576))
if [ $WIPE = 0 ]; then
    [ $((USED_G + 5)) -le $GIB ] || die "Android uses $USED_G GiB - pick at least $((USED_G + 5)) GiB (or --wipe)"
    [ -e /sys/fs/f2fs/$(basename "$DM")/resize_cur_seg ] || die "this kernel lacks the f2fs resize patch - flash the patched mrow kernel, or use --wipe"
fi

$D/gptshrink $DISK $GIB || die "the GPT check failed - nothing changed"
if [ $WIPE = 1 ]; then say "mode: WIPE (Android data is erased afterwards)"; else say "mode: keep data ($USED_G GiB used)"; fi
[ $APPLY = 1 ] || { say "DRY RUN OK - nothing changed."; exit 0; }

if [ $WIPE = 0 ]; then
    say "stopping the Android framework (screen goes black; adb stays)..."
    stop; sleep 5; sync
    echo 3 > /proc/sys/vm/drop_caches
    say "shrinking /data (can take several minutes - keep the phone on)..."
    if ! $D/f2fs_resize /data $NEW_BLOCKS --steps 3; then
        start
        die "f2fs shrink failed - GPT NOT touched. Reboot (fsck runs on boot), then check dmesg"
    fi
    sync
fi
mkdir -p $D/backup
$D/gptshrink $DISK $GIB --apply $D/backup || die "GPT write failed - restore with: dd if=$D/backup/gpt-head.bin of=$DISK"
sync
if [ $WIPE = 1 ]; then
    say "GPT DONE. Now erase userdata + metadata and let Android format them:"
    say "  adb reboot bootloader, fastboot reboot fastboot, fastboot erase userdata, fastboot erase metadata, fastboot reboot"
else
    say "DONE. Reboot; Android keeps its data."
fi
