#!/system/bin/sh
MODDIR=${0%/*}
if [ -r "$MODDIR/pid" ]; then
    read -r pid < "$MODDIR/pid"
    case "$pid" in
        ""|*[!0-9]*) exit 0 ;;
    esac
    if [ "$(readlink "/proc/$pid/exe")" = "$MODDIR/bin/battmeter" ]; then
        kill -TERM "$pid" 2>/dev/null
    fi
fi
exit 0
