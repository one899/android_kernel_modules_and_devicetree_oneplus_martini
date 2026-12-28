#!/system/bin/sh
set -u

log -t MartiniSSC 'Waiting for SLPI FastRPC nodes'
tries=0
while [ "$tries" -lt 30 ]; do
    [ -e /dev/sdsprpc-smd ] && [ -e /dev/fastrpc-sdsp ] && break
    tries=$((tries + 1))
    sleep 1
done

route=/sys/module/fastrpc/parameters/martini_sdsp_route
if [ -e "$route" ] && [ "$(cat "$route")" != Y ]; then
    if echo Y > "$route" && [ "$(cat "$route")" = Y ]; then
        log -t MartiniSSC 'SDSP routing enabled at service stage'
    else
        log -p e -t MartiniSSC 'SDSP routing unavailable at service stage'
    fi
fi
if [ -c /dev/sensors ]; then
    chown system:system /dev/sensors
    chmod 0664 /dev/sensors
    restorecon /dev/sensors
fi

if [ -e /dev/fastrpc-sdsp ]; then
    chown system:system /dev/fastrpc-sdsp
    chmod 0660 /dev/fastrpc-sdsp
    restorecon -F /dev/fastrpc-sdsp
fi
if [ -e /dev/sdsprpc-smd ]; then
    chown system:system /dev/sdsprpc-smd
    chmod 0660 /dev/sdsprpc-smd
    restorecon -F /dev/sdsprpc-smd
fi
if [ -e /dev/sdsprpc-smd-secure ]; then
    chown system:system /dev/sdsprpc-smd-secure
    chmod 0660 /dev/sdsprpc-smd-secure
    restorecon -F /dev/sdsprpc-smd-secure
fi

mkdir -p /data/vendor/sensors/scripts
chmod 0755 /data/vendor/sensors/scripts
if [ -d /vendor/etc/sensors/scripts ]; then
    for script in /vendor/etc/sensors/scripts/*; do
        [ -f "$script" ] || continue
        cp -f "$script" /data/vendor/sensors/scripts/
    done
    chmod 0660 /data/vendor/sensors/scripts/* 2>/dev/null || true
fi

setprop persist.vendor.sensors.allow_non_default_discovery true
# Let an active SSC listener and HAL finish their initial sensor discovery.
for service in vendor.sensors vendor.sensors-hal-2-0-multihal; do
    state=$(getprop "init.svc.$service")
    log -t MartiniSSC "$service state=$state"
    if [ "$state" = stopped ]; then
        setprop ctl.start "$service"
    fi
done
log -t MartiniSSC 'Sensor vendor startup compatibility applied'
