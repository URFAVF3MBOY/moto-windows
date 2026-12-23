#!/system/bin/sh
set -e
DISK=/dev/block/sdc
G=/config/usb_gadget/g1
D=$(dirname "$0")
STATE=/data/local/tmp/winmsc.loop
FN=mass_storage.0

part_range() {
    n=$(readlink -f /dev/block/by-name/$1 | sed 's|.*/||')
    s=$(cat /sys/class/block/$n/start); z=$(cat /sys/class/block/$n/size)
    echo $((s / 8)) $(((s + z) / 8 - 1))
}

area() {
    set -- $(part_range userdata); UD_END=$2
    set -- $(part_range flashinfo); FI_START=$1
    START=$((UD_END + 1)); END=$((FI_START - 1)); LEN=$((END - START + 1))
    [ $LEN -gt 262144 ] || { echo "no Windows area (userdata not shrunk?)"; exit 1; }
}

case "$1" in
info)
    area
    echo "Windows area: 4K sectors $START-$END ($((LEN / 262144)) GiB)"
    ;;
start)
    area
    if [ -s $STATE ] && [ -b "$(cat $STATE)" ]; then
        DEV=$(cat $STATE)
    else
        OFF=$(awk -v s=$START 'BEGIN { printf "%.0f", s * 4096 }')
        SZ=$(awk -v s=$LEN 'BEGIN { printf "%.0f", s * 4096 }')
        DEV=$("$D/loop4k" $DISK $OFF $SZ)
        echo "$DEV" > $STATE
    fi
    echo "Windows area = $DEV, $(blockdev --getsize64 $DEV) bytes, $(blockdev --getss $DEV)-byte sectors"
    MP=$(command -v magiskpolicy || echo /data/adb/magisk/magiskpolicy)
    "$MP" --live "allow kernel loop_device blk_file { read write open getattr ioctl }" \
        || echo "warning: could not add the SELinux rule - the PC will only be able to read"
    getprop sys.usb.config > $STATE.usb
    echo 0 > $G/functions/$FN/lun.0/ro 2>/dev/null || true
    echo 0 > $G/functions/$FN/lun.0/removable 2>/dev/null || echo "warning: could not make the drive non-removable"
    echo 1 > $G/functions/$FN/lun.0/nofua 2>/dev/null || true
    echo "$DEV" > $G/functions/$FN/lun.0/file
    setprop sys.usb.config acm_gs0gs3
    echo "USB drive on: the PC should now see a $((LEN / 262144)) GiB disk (Linux File-Stor Gadget)"
    ;;
stop)
    PREV=$(cat $STATE.usb 2>/dev/null || true); [ -n "$PREV" ] && [ "$PREV" != acm_gs0gs3 ] || PREV=adb
    setprop sys.usb.config none
    sleep 2
    rm -f $G/configs/b.1/f1 $G/configs/b.1/f2 $G/configs/b.1/f3 $G/configs/b.1/f4 $G/configs/b.1/f5
    setprop sys.usb.config "$PREV"
    sleep 3
    echo "" > $G/functions/$FN/lun.0/file 2>/dev/null || true
    sync; blockdev --flushbufs $DISK 2>/dev/null || true
    [ -s $STATE ] && losetup -d "$(cat $STATE)" 2>/dev/null || true
    rm -f $STATE $STATE.usb
    echo "USB drive off (USB mode back to $PREV)"
    ;;
*)
    echo "usage: winmsc.sh start|stop|info"; exit 2 ;;
esac
