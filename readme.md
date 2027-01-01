![TRobot](assets/trobot.svg)

<p align="center">
  <strong>T</strong>GU <strong>R</strong>obot: The next robot embedded development framework.<br>
  面向达妙 DM-MC-Board02 的嵌入式开发框架
</p>

## 快速开始

```sh
git clone --recurse-submodules https://github.com/lym12321/trobot.git
cd trobot
```

用 STM32CubeMX 打开 `trobot.ioc`，点击 **Generate Code**。

### 编译

编译需要 Arm GNU Toolchain、Ninja 和 CMake 3.22 及以上版本。预设可选 `Debug` 或 `Release`。

```sh
cmake --preset Debug
cmake --build --preset Debug
```

### 烧录

用 OpenOCD 烧录固件。ST-Link 使用 `config/stlink.cfg`，DAPLink 等 CMSIS-DAP 探针使用 `config/daplink.cfg`。

```sh
openocd -f config/stlink.cfg -c "program build/Debug/trobot.elf reset exit"
```

看到 `Verified OK` 后，将开发板静置至少 5 秒。启动完成时蜂鸣器连响两声，RGB 灯开始渐变。

## 应用开发

应用层使用 C++23。CMake 会自动编译 `app/` 下的 `.c`、`.cc` 和 `.cpp` 文件。

以底盘控制为例，参照 [`example_task`](app/task/example_task.cc) 的创建流程添加独立任务。

1. 新建 `app/task/chassis_task.cc`，在 `void chassis_task(void *)` 中编写控制循环。
2. 在 [main.cc](app/main/main.cc) 中声明 `chassis_task`，由 `app_entrance()` 调用 `os::task::create()` 创建任务。

| 目录 | 内容 |
| --- | --- |
| app | 应用入口和 FreeRTOS 任务 |
| components | 电机、遥控、姿态解算、PID |
| bsp | STM32H723 板级驱动 |
| config | 链接脚本和 OpenOCD 配置 |
| docs | [硬件手册](docs/DM-MC-Board02_User_Manual_V1.1.pdf)、[调试与日志](docs/board-debug.md)、[迁移](docs/migration.md) |

### 可选组件

按需选择下列组件，添加后重新运行 `cmake --preset Debug`。

```sh
git submodule add -f https://github.com/lym12321/tr_comp_cmsis_dsp.git components/cmsis-dsp
git submodule add -f https://github.com/lym12321/tr_comp_robomaster.git components/robomaster
git submodule add -f https://github.com/lym12321/tr_comp_bridge.git components/bridge
```

需要通过 `trobotd` 收发数据或测量链路带宽时，添加 Bridge。示例固件默认通过 USB Bulk 发布 `test` 并接收 `rx_test`，也可以[切换到 CDC 或 UART7](docs/board-debug.md#选择-usb-接口)。
