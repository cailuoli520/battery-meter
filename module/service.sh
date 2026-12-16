#!/system/bin/sh
MODDIR=${0%/*}
cd "$MODDIR" || exit 1
if command -v setsid >/dev/null 2>&1; then
    setsid ./bin/battmeter run </dev/null >>daemon.log 2>&1 &
else
    nohup ./bin/battmeter run </dev/null >>daemon.log 2>&1 &
fi
exit 0
