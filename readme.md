# TRobot

**T**GU **R**obot: The next robot embedded development framework.

## 构建与烧录

构建工具包括 Git、STM32CubeMX、CMake、Ninja 和 Arm GNU Toolchain。

```sh
git clone --branch dev --recurse-submodules https://github.com/lym12321/trobot.git
cd trobot
```

在 STM32CubeMX 中打开 `trobot.ioc`，执行 **Generate Code**，然后直接构建。工程使用 `config/STM32H723XG_FLASH.ld`，CubeMX 在根目录生成的脚本可留在原处。

```sh
cmake --preset Debug
cmake --build --preset Debug
```

调试固件输出至 `build/Debug/trobot.elf`。优化构建使用 `Release` 预设。

连接 ST-Link 后，用 OpenOCD 烧录 Debug 固件。使用 DAPLink 时，将配置文件换成 `config/daplink.cfg`。两种配置都会在烧录后自动校验。

```sh
openocd -f config/stlink.cfg -c "program build/Debug/trobot.elf reset exit"
```

串口终端、GDB 调试及板载日志导出见[板上调试指南](docs/board-debug.md)。

## 项目结构

- `app/` 实现机器人行为，在 `app/main/main.cc` 的 `app_entrance()` 中创建应用任务。
- `components/` 提供可复用的驱动和算法，各组件导出 `components::<name>` CMake 目标。
- `config/` 保存链接脚本和 ST-Link、CMSIS-DAP 的 OpenOCD 配置。
- `bsp/` 封装板载外设，提供 `bsp_*` C 接口。

<img src="assets/architecture.png" width="640" alt="trobot 分层架构">

## 可选组件

CMake 自动发现 `components/` 下的组件，并将导出 `components::<目录名>` 目标的组件链接到应用。安装可选组件后，重新配置 CMake 即可使用。

```sh
git submodule add -f https://github.com/lym12321/tr_comp_cmsis_dsp.git components/cmsis-dsp
git submodule add -f https://github.com/lym12321/tr_comp_robomaster.git components/robomaster
```
