#!/bin/bash
export MSYS_NO_PATHCONV=1 PYTHONIOENCODING=utf-8
N=${1:-4}
cd "$(dirname "$0")/../.."
for i in $(seq 1 "$N"); do
    while adb get-state >/dev/null 2>&1; do sleep 10; done
    echo "$(date +%T) phone left Android"
    until adb shell "su -c 'getprop sys.boot_completed'" 2>/dev/null | grep -q 1; do sleep 10; done
    sleep 20
    adb shell "su -c 'sh /data/local/tmp/mw/ufslog.sh'" >/dev/null
    adb pull /data/local/tmp/mw/ufslog.bin "images/ufslog-oobe$i.bin" >/dev/null
    t=$(python -c "import sys; d=open(sys.argv[1],'rb').read(); n=int.from_bytes(d[8:16],'little'); print(d[16:16+n].decode('latin1'))" "images/ufslog-oobe$i.bin")
    echo "$(date +%T) back in Android (round $i): $(echo "$t" | grep -E 'area: LUN' | head -1)"
    if ! echo "$t" | grep -q "StorPortInitialize"; then
        echo "no readable MwUfs log (RAM lost after a hard reset?) - stopping, look at the phone"; exit 1
    fi
    if echo "$t" | grep -q BUGCHECK; then
        echo "$t" | sed -n '/BUGCHECK/,$p' | head -20
        echo "bugcheck - stopping"; exit 1
    fi
    adb shell "su -c 'sh /data/local/tmp/mw/ufslog.sh clear >/dev/null; sh /data/local/tmp/mw/boot-windows.sh'" >/dev/null 2>&1
    echo "$(date +%T) started Windows again"
done
echo "done after $N rounds"
