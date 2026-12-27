# CherryUSB DWC2 关闭 EP8 时误屏蔽 EP0 中断

在 TRobot 同时启用三路 CDC、WinUSB 和 MSC 时，日志盘使用 EP8 IN（`0x88`）。旧驱动能完成首次枚举和读盘，执行 MSC Bulk-Only Reset 后，主机再读设备描述符就会超时。这个现象在 DM-MC02 的 QEMU 模型中复现，触发条件是放开 BSP 的 EP7 上限并使用旧驱动。原 BSP 会在初始化时拒绝该组合。

## 第一次写错的位置

`usbd_ep_open()` 为 EP8 IN 设置 `DAINTMSK` 的 bit 8。关闭时，`usbd_ep_close()` 先取出端点号 8，再用 `ep_idx & 0x07` 选择中断位。结果为 0，驱动清除了 EP0 IN 的 bit 0。OUT 方向同理，误清 bit 16，留下 bit 24。重新打开 EP8 只会设置 EP8 对应的位。

`USBD_IRQHandler()` 按 `DAINT & DAINTMSK` 分发事件。即使 EP0 已有待处理中断，掩码也会把它滤掉。修复将 IN、OUT 更新 `DAINTMSK` 和 `DEACHMSK` 的四处掩码改为 `0x0f`，保留完整的四位端点号。[驱动源码](../bsp/third_party/cherryusb/port/dwc2/usb_dc_dwc2.c)

这四处写法来自上游提交 `a5045975`。上游 `v1.6.1` 和项目 fork `f70480dc` 的驱动都能复现。上游 `v1.7.0` 的源码仍有同样的掩码。[引入提交](https://github.com/cherry-embedded/CherryUSB/commit/a50459755b4013de59d62189c463a9f671d89fe7) · [v1.6.1](https://github.com/cherry-embedded/CherryUSB/blob/c9625ffa773ad10b8824d1b5361bca2ccc1f3d1e/port/dwc2/usb_dc_dwc2.c#L767-L814) · [v1.7.0](https://github.com/cherry-embedded/CherryUSB/blob/b8558218b2b6477665c8c618917f16d0ad9d7dda/port/dwc2/usb_dc_dwc2.c#L1254-L1280)

## 在电脑上复现

每次只启用同方向的 EP0 和一个待关闭端点。关闭后应只剩 EP0，再注入一次 EP0 IN 传输完成或 OUT SETUP 事件。四次关闭均返回 `0`。下表是两份旧驱动和修复版的实测值，两个掩码寄存器在 RAM 中的读数相同。

| 关闭地址 | 初始掩码 | 旧版关闭后 | 修复后 | EP0 回调次数（旧版 → 修复后） |
| --- | --- | --- | --- | --- |
| `0x87` IN | `00000081` | `00000001` | `00000001` | 1 → 1 |
| `0x88` IN | `00000101` | `00000100` | `00000001` | 0 → 1 |
| `0x07` OUT | `00810000` | `00010000` | `00010000` | 1 → 1 |
| `0x08` OUT | `01010000` | `01000000` | `00010000` | 0 → 1 |

在 TRobot 根目录用 PowerShell 运行下段命令。需要已初始化的 CherryUSB 子模块、Git、带 `rdimon.specs` 的 `arm-none-eabi-gcc` 和支持 `mps2-an500` 的 `qemu-system-arm`。实测使用 Arm GNU Toolchain 15.3 和 QEMU 8.2.2。脚本从本文提取 C 代码，依次链接两份历史驱动和工作区驱动。旧版输出 `exit 1`，修复版四行的 `cb` 都为 1，输出 `exit 0`。

```powershell
$usb = 'bsp/third_party/cherryusb'
$doc = Get-Content -Raw -Encoding utf8 docs/cherryusb-ep8.md
$source = [regex]::Match($doc, '(?ms)^```c\r?\n(.*?)^```').Groups[1].Value
New-Item -ItemType Directory -Force tmp | Out-Null
$file = Join-Path tmp ([IO.Path]::GetRandomFileName())
$flags = @('-mcpu=cortex-m7', '-mthumb', '-std=gnu17', '-Os', '-fno-strict-aliasing',
           '-ffunction-sections', '-fdata-sections', '--specs=rdimon.specs',
           '-Wl,--gc-sections,-u,vectors,--section-start=.vectors=0',
           '-Ibsp/internal/cherryusb', "-I$usb", "-I$usb/common", "-I$usb/core", "-I$usb/port/dwc2")
try {
    Set-Content -Encoding ascii "$file.c" $source
    foreach ($rev in 'v1.6.1', 'f70480dc', 'worktree') {
        $driver = "$usb/port/dwc2/usb_dc_dwc2.c"
        if ($rev -ne 'worktree') {
            $driver = "$file-driver.c"
            git -C $usb show ($rev + ':port/dwc2/usb_dc_dwc2.c') | Set-Content -Encoding ascii $driver
            if ($LASTEXITCODE) { throw "git show $rev failed" }
        }
        arm-none-eabi-gcc @flags "$file.c" $driver -o "$file.elf"
        if ($LASTEXITCODE) { throw "compile $rev failed" }
        Write-Host $rev
        qemu-system-arm -M mps2-an500 -display none -serial none -monitor none -semihosting -kernel "$file.elf"
        Write-Host "exit $LASTEXITCODE"
    }
} finally {
    Remove-Item -LiteralPath "$file.c", "$file-driver.c", "$file.elf" -ErrorAction SilentlyContinue
}
```

探针在 Cortex-M7 上执行驱动原有的 `usbd_ep_close()` 和 `USBD_IRQHandler()`。用 RAM 代替寄存器，端点处于空闲状态（`EPENA=0`），直接注入中断状态，以隔离端点编号选择和中断分发。该实验覆盖驱动写入的位值，外设禁用握手和总线时序需另行验证。

```c
#include <stdio.h>
#include "usbd_core.h"
#include "usb_dwc2_reg.h"

extern void _start(void);
__attribute__((section(".vectors")))
const uintptr_t vectors[] = {0x20010000, (uintptr_t)_start};

struct usbd_bus g_usbdev_bus[1];
static uint32_t regs[0x1000 / 4];
static unsigned callbacks;

void usbd_event_ep_in_complete_handler(uint8_t bus, uint8_t ep, uint32_t n) {
    if (ep == 0x80) callbacks++;
}
void usbd_event_ep0_setup_complete_handler(uint8_t bus, uint8_t *setup) { callbacks++; }
void usbd_event_ep_out_complete_handler(uint8_t bus, uint8_t ep, uint32_t n) {}
void usbd_event_reset_handler(uint8_t bus) {}
void usbd_event_suspend_handler(uint8_t bus) {}
void usbd_event_resume_handler(uint8_t bus) {}
uint8_t usbd_get_ep0_next_state(uint8_t bus) { return USBD_EP0_STATE_IN_DATA; }
uint32_t usbd_dwc2_get_system_clock(void) { return 0; }

static int check(uint8_t ep, uint32_t before, uint32_t ep0_bit) {
    const uintptr_t base = (uintptr_t)regs;
    DWC2_GlobalTypeDef *glb = (void *)base;
    DWC2_DeviceTypeDef *dev = (void *)(base + USB_OTG_DEVICE_BASE);
    DWC2_INEndpointTypeDef *in = (void *)(base + USB_OTG_IN_ENDPOINT_BASE);
    DWC2_OUTEndpointTypeDef *out = (void *)(base + USB_OTG_OUT_ENDPOINT_BASE);
    g_usbdev_bus[0].reg_base = base;
    dev->DAINTMSK = dev->DEACHMSK = before;
    int rc = usbd_ep_close(0, ep);

    callbacks = 0;
    dev->DAINT = ep0_bit;  /* Only EP0 has a pending interrupt. */
    dev->DIEPMSK = in->DIEPINT = USB_OTG_DIEPINT_XFRC;
    dev->DOEPMSK = out->DOEPINT = USB_OTG_DOEPINT_STUP;
    glb->GINTMSK = glb->GINTSTS = (ep & 0x80) ? USB_OTG_GINTSTS_IEPINT : USB_OTG_GINTSTS_OEPINT;
    USBD_IRQHandler(0);
    printf("%02x  %08lx  %08lx  %08lx  %u  %d\n", ep, (unsigned long)before,
           (unsigned long)dev->DAINTMSK, (unsigned long)dev->DEACHMSK, callbacks, rc);
    return rc != 0 || dev->DAINTMSK != ep0_bit || dev->DEACHMSK != ep0_bit || callbacks != 1;
}

int main(void) {
    puts("ep  before    DAINTMSK  DEACHMSK  cb rc");
    int failed = check(0x87, 0x00000081, 0x00000001);
    failed |= check(0x88, 0x00000101, 0x00000001);
    failed |= check(0x07, 0x00810000, 0x00010000);
    failed |= check(0x08, 0x01010000, 0x00010000);
    return failed;
}
```

## 用 USB 控制请求验证影响

在 DM-MC02 QEMU 模型中，测试固件链接项目的 BSP、CherryUSB 核心、类驱动和 DWC2 驱动。构建时设 `TROBOT_USB_CDC_COUNT=3` 和 `TROBOT_USB_WINUSB=ON`，初始化时传入 `.cdc_count = 3`、`.winusb = true` 和有效的只读磁盘。测试用 RAM 数据提供扇区，持续调用 `bsp_usb_poll()`。两组都使用放开 EP8 的 BSP，只切换 `f70480dc` 与修复版的 DWC2 驱动。[端点分配和恢复流程](../bsp/src/usb.c) · [MSC 请求处理](../bsp/src/usb_msc.c)

每条路径从总线复位、读取描述符、设地址和 `SET_CONFIGURATION(1)` 开始。配置描述符长 253 字节，有 8 个接口。MSC 是接口 7，OUT 为 `0x05`，IN 为 `0x88`。两次请求之间让固件处理待恢复的端点。控制请求超时设为 2 秒。

| 主机操作（按顺序发送） | 旧版 | 修复后 |
| --- | --- | --- |
| 向接口 7 发 BOT Reset，依次清除 `0x88` 和 `0x05` 的 HALT，再读设备描述符 | 超时，`DAINT=0x00000001`，`DAINTMSK=0x003f01fe` | 收到 18 字节，`DAINTMSK=0x003f01ff` |
| `SET_CONFIGURATION(0)` 后发 `GET_CONFIGURATION` | 超时，`DAINT=0x00010001`，`DAINTMSK=0x00000100` | 返回 `0`，`DAINTMSK=0x00010001` |

第二条路径中，`close_endpoints()` 对编号 1 到 8 的两个方向都调用关闭函数，因此 EP0 的 IN 和 OUT 都受影响。修复后，分别在 BOT 复位、重新配置和总线复位并重新枚举后，三路 CDC 和 WinUSB 回环均成功，MSC `READ(10)` 返回两个内容正确的连续扇区和成功的 13 字节 CSW。

实板复核时，用同一组合重复两条路径，记录 `DAINTMSK` 和主机抓包，再检查 CDC、WinUSB 收发及连续读盘。板上 FIFO 复位值、端点禁用时序和 Windows 恢复行为仍待实测。
