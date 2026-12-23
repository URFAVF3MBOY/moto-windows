#!/system/bin/sh
set -e
TAR=$1
X=/data/local/tmp/msgx
rm -rf $X && mkdir -p $X
echo "extracting..."
tar -xpf "$TAR" -C $X

restore() {
    src=$X/$1; dst=/$1
    [ -d "$src" ] || { echo "skip $1 (not in backup)"; return; }
    [ -d "$dst" ] || { echo "skip $1 (app data dir missing on phone)"; return; }
    own=$(stat -c %u "$dst"); grp=$(stat -c %g "$dst")
    cgrp=$(stat -c %g "$dst/cache" 2>/dev/null || true)
    rm -rf "$dst"/* "$dst"/.[!.]* 2>/dev/null || true
    cp -a "$src"/. "$dst"/
    chown -R "$own:$grp" "$dst"
    for c in cache code_cache; do
        [ -n "$cgrp" ] && [ -d "$dst/$c" ] && chgrp -R "$cgrp" "$dst/$c"
    done
    restorecon -RF "$dst"
    echo "restored $1 (uid $own)"
}

am force-stop com.google.android.apps.messaging || true
stop
sleep 3
restore data/data/com.google.android.apps.messaging
restore data/user_de/0/com.google.android.apps.messaging
restore data/data/com.android.providers.telephony
restore data/user_de/0/com.android.providers.telephony
rm -rf $X "$TAR"
sync
echo "done - rebooting"
reboot
