# Battery Meter v2.2 · 电池计量

面向附件记录所用的 ARM64 安卓设备。电流方向采用该设备的约定，放电为正，充电为负。后台只读取电池节点，不调整充电、温控或电池参数。

## 使用

在 Magisk 或 KernelSU 管理器中安装 ARM64 模块压缩包，重启后点模块的 Action 按钮。模块 ID 仍为 `battery-meter`，可覆盖原版。安装时从本机旧模块目录复制已有统计、历史和低压记录。旧版的两个容量估计不参与新模型。正在运行的旧版本在安装之后、重启之前写入的内容可能不随升级迁移。

在 root 终端也可以运行以下命令。

```sh
cd /data/adb/modules/battery-meter
./bin/battmeter report
./bin/battmeter report -v
./bin/battmeter once
```

`report` 在内存副本上补一次当前读数，不增加学习次数、不写盘。`report -v` 额外展示电流、当前原始电量百分比、已结算段数、累计能量和 CPU 时间。`once` 立即采样并保存，`run` 由开机脚本负责。静态程序默认使用 UTC+8，已有的 `TZ` 环境变量优先。

## 三个读数的含义

- **本段充放电**按电量计 `charge_counter` 的增减累计。电量上升算充入，下降算放出，净变化为零时不拆段。即使系统处于 `Charging`，电量下降也记为净放电。能量用本段的电量变化量乘两端平均电压求和。两次采样间的正反向流动会互相抵消。
- **电量计单位**：`charge_counter` 在不同内核上可能是 mAh 或 µAh；本机实测为 mAh（`charge_counter=3249` 对应 `fg1_rm=3266000µAh`），而 `charge_full`、`charge_full_design`、`fg1_rm` 为 µAh。程序首次读到非零计数时用 `fg1_rm` 判别，缺失时用 `fg1_rsoc`/`capacity` 与 `charge_full` 比较，统一换算成 µAh 再记账。单位判定不会反复进行。
- **旧数据迁移**：v1 的 `total_in`/`total_out`/`boot_in`/`boot_out` 原本就是 µAh（例如 29678000 对应 29678 mAh），保持不变。v2.0 把 mAh 原始值误当 µAh 写入了 `state`（带 `version=2`），升级时会把其中的 `boot_in`/`boot_out`、`session`/`previous` 的 `uah`/`uwh`、`last_cc`、`shut_cc` 一次性乘以 1000；已经并入 `total_*` 的历史小幅误差保留。新状态写 `version=3`。
- **系统满充容量**直接展示驱动的 `charge_full`，设计容量单列。
- **息屏待机（深睡占比与均流）**利用 `CLOCK_BOOTTIME`（含休眠）与 `CLOCK_MONOTONIC`（不含休眠）的差值，零额外唤醒统计开机以来息屏放电期间的深度休眠占比与平均待机电流。
- **放电估算容量**来自放电电流积分与电量百分比变化。设备支持 `current_avg` 时优先使用，否则用 `current_now`。电量进度优先采用 `fg1_rsoc`，缺失时采用 `capacity`。不再用剩余电量除以同一电量计的百分比推算容量，也不输出两路偏差或健康度评分。

## 容量学习

放电下降到 90% 或以下的首个百分比变化点开始计量，在接近 10% 时结束。中途充回、百分比回升或采样长时间中断会结束该段。每段至少跨过 20 个百分点才计入，避免短段整数百分比取整影响过大。最后一个百分比停留时间不外推到下一个百分点。无需为了学习把电池放空。

相邻电流按实际经过时间做梯形积分。记 `q` 为这一段的放电量，单位 mAh，`d` 为该段下降的百分点数。汇总只保存两个累计量。

```text
q += (I前 + I后) × Δ秒 / 7200        # I 用 mA
A  = 7/8 × A + 100 × d × q
B  = 7/8 × B + d²
估算满容量 = A / B                   # mAh
```

这相当于把每段的容量估计按跨度的平方加权。相同时间权重下，跨度 60 个百分点的一段相当于跨度 20 个百分点的九段。每次新段结算，旧贡献乘 7/8。当前段在报告中预览一次，结束后才正式累计。实现内部用整数微安、毫秒和微安时，不扫描历史日志。

平均电流可能只覆盖驱动自己的时间窗。瞬时电流在快速变化的负载下还会有采样误差。电流与百分比也可能来自同一电量计。适合长期看趋势，不能据此断定电芯的绝对容量或健康度。

## 采样与保存

优先接收内核的电池变更通知，合并连续消息并使用通知内的现成字段。状态切换和跨过 3.0 V 时及时更新，普通电量百分比变化最多每 30 秒触发一次。系统不支持通知时仅按定时器工作。定时器不唤醒深度休眠的手机。

| 状态 | 定时采样间隔 |
| --- | --- |
| 电压低于 3.0 V | 5 秒，每次更新低压快照 |
| 电压低于 3.2 V 或显示电量不高于 2% | 15 秒 |
| 充电 | 大电流时 30 秒，其余 60 秒 |
| 亮屏放电 | 大电流时 60 秒，其余 120 秒 |
| 息屏放电 | 300 秒 |
| 系统报告充满 | 600 秒 |

状态在启动、充电状态变化、主动保存、正常停止或距离上次保存约 15 分钟后的采样点落盘。历史记录按显示电量或充电状态变化追加，随状态一起刷出，达到 512 KiB 后轮转。突然断电可能丢失尚未保存的常规统计。低压快照单独以临时文件替换，回到 3.0 V 及以上时清除，重启后将留存的快照记为上次低压关机。

## 借鉴的公开实现

- [高通 Gen4 电量计中的计数值换算](https://github.com/LineageOS/android_kernel_xiaomi_sm8250/blob/lineage-20/drivers/power/supply/qcom/qpnp-fg-gen4.c#L793-L811) 给出了一个将已学习容量用于计数值的具体例子，不能据此认定目标手机使用相同驱动。
- [高通按 SOC 跨度加权的学习策略](https://github.com/LineageOS/android_kernel_xiaomi_sm8250/blob/lineage-20/drivers/power/supply/qcom/fg-alg.c#L366-L410) 启发了跨段加权。本版自行实现放电电流积分与衰减最小二乘，20 个百分点、7/8 和各档采样间隔均为本版选取的参数。
- [Android HealthLoop 合并电源通知](https://github.com/LineageOS/android_hardware_interfaces/blob/lineage-22.2/health/utils/libhealthloop/HealthLoop.cpp#L126-L161) 和 [Linux 电源事件字段](https://github.com/torvalds/linux/blob/master/drivers/power/supply/power_supply_sysfs.c#L583-L617) 提供了减少重复读取的思路。
- [ACC 的电流极性说明](https://github.com/VR-25/acc/blob/master/README.md#L565-L568) 说明此符号约定依赖设备。换机或换内核后若正负相反，容量模型不适用。

## 构建

原附件仅提供已编译的核心程序。本版重新实现了原生程序，使用 Clang、LLD、Python 3 和 Alpine Linux 3.22 的 ARM64 静态库。下面的命令在源码包根目录执行。

```sh
export SYSROOT="$(mktemp -d)"
base=https://dl-cdn.alpinelinux.org/alpine/v3.22/main/aarch64
for pkg in musl-dev-1.2.5-r13 linux-headers-6.14.2-r0 compiler-rt-20.1.8-r0
do
    curl -fLsS "$base/$pkg.apk" -o "$SYSROOT/$pkg.apk"
    tar -xzf "$SYSROOT/$pkg.apk" -C "$SYSROOT" usr
done
sh build.sh
python3 pack.py
```

静态程序随包提供 [musl](https://github.com/ifduyue/musl/blob/v1.2.5/COPYRIGHT) 与 [LLVM compiler-rt](https://github.com/llvm/llvm-project/blob/release/20.x/compiler-rt/LICENSE.TXT) 的许可声明。
