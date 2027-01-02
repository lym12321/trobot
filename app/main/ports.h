#pragma once

#include "bridge/usb.h"
#include "bsp/usb.h"

namespace app {

inline constexpr bsp_usb_config_t usb{
    .cdc_count = BSP_USB_CDC_COUNT,
    .winusb = true,
    .winusb_name = "trobot bridge",
};

inline void init_bridge() {
    BSP_ASSERT(bridge::init("board", bridge::usb));
}

}
