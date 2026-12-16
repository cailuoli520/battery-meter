#!/system/bin/sh
ui_print "- Battery Meter v2.1 · ARM64"
old=/data/adb/modules/battery-meter
if [ "$old" != "$MODPATH" ] && [ -d "$old" ]; then
    ui_print "- 继承本机的电量统计和历史记录"
    for name in state history.log history.log.old shutdown_voltage shutdown_voltage.log .last_snapshot; do
        if [ -f "$old/$name" ]; then
            cp -f "$old/$name" "$MODPATH/$name"
            set_perm "$MODPATH/$name" 0 0 0600
        fi
    done
fi
set_perm "$MODPATH/bin/battmeter" 0 0 0755
set_perm "$MODPATH/service.sh" 0 0 0755
set_perm "$MODPATH/action.sh" 0 0 0755
set_perm "$MODPATH/uninstall.sh" 0 0 0755
ui_print "- 重启后从模块操作按钮查看报告"
