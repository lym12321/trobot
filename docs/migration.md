# 旧版应用迁移

更新仓库后，在项目根目录同步子模块，用 STM32CubeMX 重新生成 [`trobot.ioc`](../trobot.ioc) 对应的工程。

```sh
git submodule update --init --recursive
```

工程使用 [`config/STM32H723XG_FLASH.ld`](../config/STM32H723XG_FLASH.ld)。CubeMX 在根目录生成的链接脚本保留原样即可。

## 板级初始化

将 `bsp_hw_init()` 改为 `bsp_hw_init(&usb)`，原来的 `usb.cdc0_name` 改为 `usb.cdc_name[0]`。

Bridge 已成为默认子模块。普通启动时，Bridge 使用 USB Bulk，另有一个 CDC 串口可用于调试。原先通过 CMake 选择 CDC 或 UART7 的应用，请在 `app/main/ports.h` 中[配置端口](board-debug.md#选择-usb-接口)。

`bsp_flash_init()` 的成功返回值从 `1` 改为 `BSP_STATUS_OK`（`0`）。将 `if (!bsp_flash_init())` 改为 `if (bsp_flash_init() != BSP_STATUS_OK)`。返回值只反映参数区状态，写日志前另用 `bsp_flash_log_status() == BSP_STATUS_OK` 检查日志区。

原 `bsp/lcd.h` 的绘图功能已移至 [`components/display`](../components/display/README.md)，按键接口见 [`bsp/key.h`](../bsp/include/bsp/key.h)。

## 任务句柄

`os::task::create()` 现在是静态函数，返回新任务对象。把 `t.create(...)` 改为 `t = os::task::create(...)`，让 `t` 持有新句柄。

```cpp
auto t = os::task::create(example_task, nullptr, "example_task", 512, os::task::Priority::HIGH);
BSP_ASSERT(t);
```

只检查创建结果时，将断言中的 `os::task::static_create(...)` 换成 `os::task::create(...)`。

## 控制参数

- **DJI 电机**　`command_timeout_ms` 默认为 50 ms，指令超时后输出归零。反馈超时默认关闭，按需设置 `feedback_timeout_ms`。
- **PID**　微分项按测量值的变化计算。初始化或 `clear()` 后，首个有效样本的微分项为零。

## 重新构建

CMake 会发现 `components/` 下的组件，并将导出 `components::<目录名>` 目标的组件链接到应用。CMSIS-DSP 和 RoboMaster 裁判系统的安装命令见[可选组件](../readme.md#可选组件)。

```sh
cmake --preset Debug
cmake --build --preset Debug
```

优化构建使用 `Release` 预设，输出为 `build/Release/trobot.elf`。
