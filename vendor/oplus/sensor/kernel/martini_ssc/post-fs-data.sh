#!/system/bin/sh
set -eu
moddir=${0%/*}
# sscrpcd can open the shared RPC node before SLPI starts. Configure its
# domain 2 routing independently of ueventd creating the slow-timer node.
route=/sys/module/fastrpc/parameters/martini_sdsp_route
if [ -e "$route" ]; then
    if echo Y > "$route" && [ "$(cat "$route")" = Y ]; then
        log -t MartiniSSC 'SDSP routing enabled'
    else
        log -p e -t MartiniSSC 'Failed to enable SDSP routing'
    fi
fi

log -t MartiniSSC 'Loading 9RT sensor power and timer driver'
if [ ! -d /sys/module/martini_ssc ]; then
    if ! error=$(insmod "$moddir/martini_ssc.ko" 2>&1); then
        log -p e -t MartiniSSC "$error"
        exit 1
    fi
fi
tries=0
while [ ! -c /dev/sensors ] && [ "$tries" -lt 20 ]; do
    sleep 0.05
    tries=$((tries + 1))
done
if [ -c /dev/sensors ]; then
    chown system:system /dev/sensors
    chmod 0664 /dev/sensors
    restorecon /dev/sensors
else
    log -p w -t MartiniSSC 'Waiting for ueventd to publish /dev/sensors at service stage'
fi
