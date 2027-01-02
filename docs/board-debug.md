# TRobot 板上调试

## 烧录固件或连接 GDB

在仓库根目录构建 Debug 固件，再按探针选择一条烧录命令。看到 `Verified OK` 表示校验通过。

```sh
cmake --build --preset Debug
openocd -f config/stlink.cfg -c "program build/Debug/trobot.elf reset exit"   # ST-Link
openocd -f config/daplink.cfg -c "program build/Debug/trobot.elf reset exit"  # DAPLink 或 CMSIS-DAP
```

调试板上已有的固件时，先确认 `build/Debug/trobot.elf` 与板上版本一致。按实际探针启动 OpenOCD，两个命令选一个。

```sh
openocd -f config/stlink.cfg     # ST-Link
openocd -f config/daplink.cfg    # DAPLink 或 CMSIS-DAP
```

在另一个终端运行 `arm-none-eabi-gdb build/Debug/trobot.elf`。以下 GDB 命令会在复位后停到应用入口。

```gdb
target extended-remote localhost:3333
monitor reset halt
break app_entrance
continue
```

结束调试时，在 GDB 提示符下恢复运行，再断开连接。

```gdb
monitor resume
detach
```

<details>
<summary>在 CLion 中配置构建和烧录</summary>

1. 在 CMake 设置中停用默认 profile，启用 **Debug preset**。[CMake 配置截图](../assets/Cmake.png)
2. 打开 **Run/Debug Configurations**，添加 **OpenOCD Download & Run**。[打开配置窗口](../assets/OpenOCD_1.png) · [选择配置类型](../assets/OpenOCD_2.png)
3. 选择构建目标 `trobot`，并选用与探针匹配的 `.cfg` 文件。[目标和探针配置截图](../assets/OpenOCD_3.png)

工程使用 [`config/STM32H723XG_FLASH.ld`](../config/STM32H723XG_FLASH.ld)。CubeMX 重新生成后，根目录的链接脚本可保留原样。

</details>

## 从板上复制日志

按住板载 **USER** 键上电，或按住 **USER** 再按 **RESET**。USB 初始化成功时亮蓝灯，失败时亮红灯。电脑识别出只读磁盘后，复制根目录的日志文件。复制完成后弹出磁盘，松开 **USER**，再按 **RESET** 恢复应用。空日志只有列名，损坏的片段标作 `[damaged log data]`。

默认卷标为 `TROBOT`，日志文件为 `FLASH.LOG`。可以修改 `LOG_DISK_LABEL` 和 `LOG_DISK_FILENAME` 的默认值，或通过编译定义覆盖。两个宏都使用 ASCII 字符串字面量。卷标最多 11 个字符，首字符不能是空格。文件名采用无空格的 FAT 8.3 短名，主名最多 8 个字符、扩展名最多 3 个字符。固件会把卷标转成大写。文件主名或扩展名全为小写时，固件会设置对应的 NTRes 大小写标志，例如 `run.txt` 可显示为小写。同一段名称内部混用大小写需要长文件名。长度、字符或格式不合法时编译失败。Windows 实际分配的盘符由系统决定。宏定义见 `components/utils/include/utils/log_disk.h`。

如果盘中的 `ERROR.TXT` 显示 `Log export unavailable`，固件可能读不到 Flash、无法确定日志扇区的顺序，或没有足够的内存导出。需要保留现场时，先保持维护模式，备份板载 W25Q64 的原始日志区。普通启动时，无法恢复顺序的日志区保留原始数据，日志写入保持禁用。确认备份后，可在普通启动完成 `bsp_hw_init()` 后显式调用 `bsp_flash_log_clean()` 清空日志区。清理成功后复位即可恢复日志写入。维护模式始终只读。

## 选择 USB 接口

普通启动时，Bridge 默认通过 USB Bulk 通信，另有一个 CDC 端口可用于调试。Linux 上的 `trobotd` 根据 USB 接口名 `trobot bridge` 自动挂载设备。

要改用串口，在 [ports.h](../app/main/ports.h) 中包含 `bridge/serial.h`，移除 `.winusb` 和 `.winusb_name`，将 `bridge::usb` 改为 `bridge::serial{E_UART_7}` 或 `bridge::serial{E_USB_CDC_0}`。使用 CDC 0 时，至少启用一个 CDC 端口，并设置 `.cdc_name = {"trobot bridge"}`。

CMake 选项 `TROBOT_USB_CDC_COUNT` 指定普通启动的 CDC 端口数（0 到 3，默认 1）。[端口配置](../app/main/ports.h) 中的 `.winusb` 控制 WinUSB，`.cdc_name[i]` 指定第 i 路 CDC 的接口名，默认是 `trobot cdc`。下面的调用只启用一个 CDC 端口。

```cpp
bsp_usb_config_t usb{};
usb.cdc_count = 1;
uint32_t hw_failed = bsp_hw_init(&usb);
```

C 和 C++ 调用者都必须传入配置对象的地址。传入全零配置可关闭 USB。关闭 WinUSB 时，需将 Bridge 切换到串口或移除 `app::init_bridge()` 调用。首次初始化后，切换组合需要复位。

维护启动直接调用 `bsp_usb_init(&usb)`，只启用 CDC 0 和只读日志盘。即使普通启动的 CDC 端口数设为 0，固件也为维护模式预留一个端口。接入自定义磁盘时，磁盘描述和上下文需在连接和重连期间保持有效，由一个任务周期调用 `bsp_usb_poll()`，每次最多读取一个 512 字节扇区。

同时启用三路 CDC、WinUSB 和日志盘时，将 `TROBOT_USB_CDC_COUNT` 设为 3，初始化时传入 `.cdc_count = 3`、`.winusb = true` 和有效的 `.disk`。日志盘使用 OUT `0x05` 和 IN `0x88`。`bsp_usb_init()` 会检查端点数量、方向和 FIFO 容量，资源不足时返回 `BSP_STATUS_ERROR`。

仅启用一个 CDC 端口和 WinUSB 时，WinUSB 端点是 OUT `0x05` 和 IN `0x84`。`bsp_usb_winusb_send()` 成功后会借用 4 字节对齐的发送缓冲区。等 `bsp_usb_winusb_tx_busy()` 返回 `false` 后再修改或释放它。

普通启动不挂磁盘时，BSP 每 5 ms 自动检查一次 USB 端点是否需要恢复，应用无需调用 `bsp_usb_poll()`。在普通任务的临界区外初始化 USB，首次启动恢复定时器时可能等待命令入队。挂载磁盘时，仍由同一个任务调用 `bsp_usb_poll()` 处理端点恢复和读盘。

板子独立供电时，当前配置没有启用 VBUS 感知。拔线后，总线约 3 ms 无活动就会触发挂起。固件会丢弃 CDC 和 WinUSB 的待发数据。挂盘时，拔线和主机挂起期间也要继续轮询。停发超时会在下次检查时重试，期间 WinUSB 仍占用发送缓冲区。

挂起会切换 CDC 会话，保留 OUT 接收、端点的 DATA PID 和 HALT 状态，以及日志盘的读盘进度。普通恢复无需重开端点。主机取消配置时关闭端点，重新配置时从 DATA0 开始。

## 在串口或 USB CDC 上查看告警

默认固件将 `WARNING` 和 `ERROR` 写入板载 Flash。要同时查看实时输出，在 `init_components()` 中的 `ins::init()` 之前加上下面这行。使用 CDC 版 Bridge 时，CDC 0 已被占用，调试请另选空闲端口。使用硬件串口时，把两个示例中的 `E_USB_CDC_0` 都换成 `E_UART_1`。[应用入口](../app/main/main.cc)

```cpp
logger::init(E_USB_CDC_0, logger::INFO);
```

在 `ins::init()` 之后启用终端并注册需要的命令。CDC 终端可以在电脑枚举串口前初始化。

```cpp
terminal::init(E_USB_CDC_0);
logger::register_terminal_commands();
ins::register_terminal_commands();
```

在终端运行 `log tail`，可查看 Flash 末尾 512 字节内的完整记录，包括上次启动保留的告警。要使用音乐命令，先调用 `music::init()`，再调用 `music::register_terminal_commands()`。

## 校准 IMU

先停用依赖姿态反馈的控制任务。校准期间 `ins::ready()` 仍为真，姿态数据会暂停更新。将板放稳后，在终端运行 `imu calibrate`，保持静止直到提示校准结束。前 1000 帧用于估算零偏参考，进度保持为零。随后连续采样至少 30 秒，全程约 32 秒。检测到运动或样本序号跳变时，会重新估算零偏参考。若 IMU 读取失败，本次校准终止，保留原有零偏。

采样时可按 **Ctrl+C** 取消。断开 CDC 后校准仍会继续，重连后用 `imu` 查看进度和保存结果。

## 通过 RTT 输出短消息

要从探针观察任务是否运行到某处，可以在那里输出一条短消息，在 RTT 上行通道 0 查看。同一通道由一个任务写入。

```c
#include "bsp/rtt.h"

bsp_rtt_printf("entered example task\n");
```

这个调用最多写入 255 字节。通道空间不足时会立即返回 `BSP_STATUS_BUSY`，适合允许丢失的调试输出。启用 `TROBOT_ENABLE_SYSTEMVIEW=ON` 后，SystemView 事件使用上行通道 1。

按本文开头的说明启动 OpenOCD。任务首次执行上述调用后，用 Telnet 连接 `127.0.0.1:4444`，执行以下命令，让 OpenOCD 在 D2 SRAM 的 32 KiB 范围内搜索 RTT 控制块。

```tcl
rtt setup 0x30000000 0x8000 "SEGGER RTT"
rtt start
rtt server start 9090 0
```

用 TCP 客户端连接 `127.0.0.1:9090`，即可看到上行通道 0 输出的 `entered example task`。
