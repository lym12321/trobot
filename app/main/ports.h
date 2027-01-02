#pragma once

#include "bsp/usb.h"
#ifdef TROBOT_BRIDGE
#include "bridge/serial.h"
#include "bridge/usb.h"
#endif

namespace app {

#if defined(TROBOT_BRIDGE_PORT_USB)
inline constexpr auto bridge_port = bridge::usb;
inline constexpr bsp_usb_config_t usb{
    .cdc_count = BSP_USB_CDC_COUNT,
    .winusb = true,
    .winusb_name = "trobot bridge",
};
#elif defined(TROBOT_BRIDGE_PORT_CDC)
inline constexpr auto bridge_port = bridge::serial{E_USB_CDC_0};
inline constexpr bsp_usb_config_t usb{
    .cdc_count = BSP_USB_CDC_COUNT,
    .cdc_name = {"trobot bridge"},
};
#else
inline constexpr bsp_usb_config_t usb{.cdc_count = BSP_USB_CDC_COUNT};
#ifdef TROBOT_BRIDGE_PORT_UART7
inline constexpr auto bridge_port = bridge::serial{E_UART_7};
#endif
#endif

inline void init_bridge() {
#ifdef TROBOT_BRIDGE
    BSP_ASSERT(bridge::init("board", bridge_port));
#endif
}

}
