#!/system/bin/sh
set -eu
moddir=${0%/*}
log -t MartiniSSC 'Loading 9RT sensor power and timer driver'
if [ ! -d /sys/module/martini_ssc ]; then
    if ! error=$(insmod "$moddir/martini_ssc.ko" 2>&1); then
        log -p e -t MartiniSSC "$error"
        exit 1
    fi
fi
chown system:system /dev/sensors
chmod 0664 /dev/sensors
restorecon /dev/sensors
