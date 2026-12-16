#!/system/bin/sh
MODDIR=${0%/*}
exec "$MODDIR/bin/battmeter" report
