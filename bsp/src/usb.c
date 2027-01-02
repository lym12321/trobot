#include "bsp/usb.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "ring.h"
#include "cdc.h"
#include "bsp/recovery.h"
#include "bsp/sys.h"
#include "usb_dwc2_param.h"
#include "usbd_cdc_acm.h"
#include "usb_msc_port.h"
#include "usbd_msc.h"
#include "usbd_core.h"

enum { USB_BUS_ID = 0, USB_PACKET_SIZE = 64 };
enum { USB_RX_FIFO_WORDS = 5 + 8 + USB_PACKET_SIZE / 4 + 1 + 2 * 8 + 1 };

static bsp_usb_config_t active;
static bool initialized;
static char serial_number[16];
static uint8_t last_in, last_ep, cdc_out_base, cdc_int_base, win_out, win_in, msc_out, msc_in;
static volatile enum { USB_CLOSED, USB_NO_CLEANUP, USB_STOP_TX, USB_CLOSE_ALL } cleanup;
enum { MSC_NORMAL = 0, MSC_HALT_IN = 1, MSC_HALT_OUT = 2, MSC_WAIT_RESET = 4 };
static volatile uint8_t msc_recovery;
static volatile uint8_t retry_mask;

#define CDC_OUT_EP(i) (cdc_out_base + (i))
#define CDC_IN_EP(i) (0x81U + 2U * (i))
#define CDC_INT_EP(i) (cdc_int_base + 2U * (i))

typedef enum {
    USB_TX_IDLE,
    USB_TX_ACTIVE,
    USB_TX_ZLP,
    USB_TX_STOPPING,
} usb_tx_state_e;

static void serial_append_hex(char *dst, uint32_t value, uint8_t digits) {
    for (uint8_t index = 0; index < digits; index++) {
        const uint8_t digit = (uint8_t) (value >> 28U);
        dst[index] = digit < 10U
            ? (char) ('0' + (char) digit)
            : (char) ('A' + (char) digit - 10);
        value <<= 4U;
    }
}

static void make_serial_number(void) {
    serial_append_hex(serial_number, HAL_GetUIDw0() + HAL_GetUIDw2(), 8);
    serial_append_hex(serial_number + 8, HAL_GetUIDw1(), 4);
    if (active.cdc_count == 1 && active.winusb && !active.disk) {
        serial_number[12] = 'C';
        serial_number[13] = '\0';
    } else {
        serial_number[12] = (char) ('0' + active.cdc_count);
        serial_number[13] = active.winusb ? 'W' : 'S';
        serial_number[14] = active.disk ? 'D' : 'N';
        serial_number[15] = '\0';
    }
}

static bool ep_supported(const struct dwc2_hw_params *hw, uint8_t ep) {
    const uint8_t idx = ep & 0x7fU;
    return idx <= hw->num_dev_ep &&
        ((hw->dev_ep_dirs >> (2U * idx)) & (ep & 0x80U ? 2U : 1U)) == 0;
}

static uint16_t tx_fifo_words(uint8_t ep) {
    /* Seven packets minimized TXFE interrupts on the H723 with the half-empty threshold. */
    const unsigned packets = active.winusb && ep == (win_in & 0x7fU) ? 7U : 1U;
    return packets * (USB_PACKET_SIZE / 4U);
}

static bool validate_fifo(void) {
    struct dwc2_hw_params hw;
    dwc2_get_hwparams(USB_OTG_HS_PERIPH_BASE, &hw);
    if (2U * active.cdc_count + active.winusb + (active.disk != NULL) > hw.num_dev_in_eps ||
        !hw.en_multiple_tx_fifo || !hw.enable_dynamic_fifo ||
        (USB_OTG_HS->GRXFSIZ & 0xFFFFU) < USB_RX_FIFO_WORDS) return false;
    for (uint8_t i = 0; i < active.cdc_count; i++) {
        if (!ep_supported(&hw, CDC_OUT_EP(i)) || !ep_supported(&hw, CDC_IN_EP(i)) ||
            !ep_supported(&hw, CDC_INT_EP(i))) return false;
    }
    if (active.winusb && (!ep_supported(&hw, win_out) || !ep_supported(&hw, win_in))) return false;
    if (active.disk && (!ep_supported(&hw, msc_out) || !ep_supported(&hw, msc_in))) return false;
    uint32_t total = USB_RX_FIFO_WORDS;
    for (uint8_t ep = 0; ep <= last_in; ep++) {
        const uint32_t size = ep == 0 ? USB_OTG_HS->DIEPTXF0_HNPTXFSIZ >> 16U
                                      : USB_OTG_HS->DIEPTXF[ep - 1U] >> 16U;
        const uint16_t words = tx_fifo_words(ep);
        if (size < words) return false;
        total += words;
    }
    return total <= hw.total_fifo_size;
}

typedef struct {
    struct usbd_interface control;
    struct usbd_interface data;
    struct usbd_endpoint out;
    struct usbd_endpoint in;
    bsp_frame_ring_t tx_queue;
    USB_MEM_ALIGNX uint8_t tx_buffer[BSP_SERIAL_BUFFER_SIZE];
    USB_MEM_ALIGNX uint8_t rx_buffer[2][USB_PACKET_SIZE];
    struct cdc_line_coding line_coding;
    bsp_serial_callback_t callback;
    bsp_usb_tx_callback_t tx_callback;
    usb_tx_state_e tx_state;
    uint16_t tx_length;
    uint8_t rx_active;
    bool ready;
    uint32_t session;
} cdc_channel_t;

static cdc_channel_t cdc_channels[BSP_USB_CDC_CAPACITY];

static void cdc_reset(cdc_channel_t *channel) {
    bsp_frame_ring_reset(&channel->tx_queue);
    channel->tx_state = USB_TX_IDLE;
    channel->tx_length = 0;
}

static int cdc_start_write(cdc_channel_t *channel) {
    return usbd_ep_start_write(
        USB_BUS_ID,
        channel->in.ep_addr,
        channel->tx_buffer,
        channel->tx_length
    );
}

static void cdc_out_callback(uint8_t busid, uint8_t ep, uint32_t nbytes) {
    (void) busid;
    const uint8_t index = (uint8_t) (ep - cdc_out_base);
    if (index >= active.cdc_count) return;
    cdc_channel_t *const channel = &cdc_channels[index];
    if (!channel->ready) return;
    const uint8_t completed = channel->rx_active;
    channel->rx_active ^= 1U;

    const int read_status = usbd_ep_start_read(
        USB_BUS_ID,
        channel->out.ep_addr,
        channel->rx_buffer[channel->rx_active],
        USB_PACKET_SIZE
    );
    if (read_status != 0) {
        const unsigned long state = bsp_sys_enter_critical();
        channel->ready = false;
        const uint8_t intf = (uint8_t) (2U * index + 1U);
        if (intf < 8U) retry_mask |= (uint8_t) (1U << intf);
        bsp_sys_exit_critical(state);
    }
    if (nbytes <= USB_PACKET_SIZE && nbytes > 0 && channel->callback != NULL) {
        channel->callback(
            (bsp_serial_t) (E_USB_CDC_0 + index),
            channel->rx_buffer[completed],
            nbytes
        );
    }
    /* The completed packet still belongs to the previous session. */
    if (read_status != 0) channel->session++;
}

static void cdc_in_callback(uint8_t busid, uint8_t ep, uint32_t nbytes) {
    (void) busid;
    (void) nbytes;
    const uint8_t index = (uint8_t) (((ep & 0x7FU) - 1U) / 2U);
    if (index >= active.cdc_count) return;
    cdc_channel_t *const channel = &cdc_channels[index];
    if (!channel->ready) return;

    const unsigned long state = bsp_sys_enter_critical();
    bsp_usb_tx_callback_t notify = NULL;
    int status = 0;
    if (channel->tx_state == USB_TX_ACTIVE && channel->tx_length % USB_PACKET_SIZE == 0) {
        channel->tx_state = USB_TX_ZLP;
        status = usbd_ep_start_write(USB_BUS_ID, ep, NULL, 0);
    } else if (channel->tx_state != USB_TX_IDLE) {
        if (bsp_frame_ring_pop(&channel->tx_queue, channel->tx_buffer, &channel->tx_length)) {
            notify = channel->tx_callback;
            channel->tx_state = USB_TX_ACTIVE;
            status = cdc_start_write(channel);
        } else {
            channel->tx_state = USB_TX_IDLE;
        }
    }
    if (status != 0) cdc_reset(channel);
    bsp_sys_exit_critical(state);
    if (notify) notify();
}

static bool win_ready;
static USB_MEM_ALIGNX uint8_t winusb_rx_buffer[2][BSP_USB_WINUSB_REQUEST_SIZE];
static bool winusb_zlp;
static uint8_t winusb_rx_active;
static uint32_t winusb_session;
static usb_tx_state_e winusb_tx_state;
static bsp_usb_winusb_callback_t winusb_callback;
static bsp_usb_tx_callback_t winusb_tx_callback;
static struct usbd_interface winusb_interface;

static void winusb_out_callback(uint8_t busid, uint8_t ep, uint32_t nbytes) {
    (void) busid;
    if (!win_ready) return;
    const uint8_t completed = winusb_rx_active;
    winusb_rx_active ^= 1U;
    const int read_status = usbd_ep_start_read(
        USB_BUS_ID,
        ep,
        winusb_rx_buffer[winusb_rx_active],
        BSP_USB_WINUSB_REQUEST_SIZE
    );
    if (read_status != 0) {
        const unsigned long state = bsp_sys_enter_critical();
        win_ready = false;
        const uint8_t intf = (uint8_t) (2U * active.cdc_count);
        if (intf < 8U) retry_mask |= (uint8_t) (1U << intf);
        bsp_sys_exit_critical(state);
    }
    if (nbytes <= BSP_USB_WINUSB_REQUEST_SIZE && nbytes > 0 && winusb_callback != NULL) {
        winusb_callback(winusb_rx_buffer[completed], nbytes);
    }
    if (read_status != 0) winusb_session++;
}

static void winusb_in_callback(uint8_t busid, uint8_t ep, uint32_t nbytes) {
    (void) busid;
    (void) nbytes;
    if (!win_ready) return;
    const unsigned long state = bsp_sys_enter_critical();
    if (winusb_tx_state == USB_TX_ACTIVE && winusb_zlp) {
        winusb_tx_state = usbd_ep_start_write(USB_BUS_ID, ep, NULL, 0) == 0
            ? USB_TX_ZLP : USB_TX_IDLE;
    } else {
        winusb_tx_state = USB_TX_IDLE;
    }
    const bsp_usb_tx_callback_t notify = winusb_tx_state == USB_TX_IDLE ? winusb_tx_callback : NULL;
    bsp_sys_exit_critical(state);
    if (notify) notify();
}

static struct usbd_endpoint winusb_out = { .ep_addr = 0, .ep_cb = winusb_out_callback };
static struct usbd_endpoint winusb_in = { .ep_addr = 0, .ep_cb = winusb_in_callback };

static bool open_ep(uint8_t busid, uint8_t ep, uint8_t type, uint16_t mps) {
    /* SET_INTERFACE may have already reopened the endpoint. */
    const uintptr_t USBx_BASE = g_usbdev_bus[busid].reg_base;
    const unsigned idx = ep & 0x7fU;
    if (ep & 0x80U) {
        if (USBx_INEP(idx)->DIEPCTL & USB_OTG_DIEPCTL_USBAEP) return true;
    } else if (USBx_OUTEP(idx)->DOEPCTL & USB_OTG_DOEPCTL_USBAEP) return true;
    const struct usb_endpoint_descriptor desc = {
        .bEndpointAddress = ep, .bmAttributes = type, .wMaxPacketSize = mps,
    };
    return usbd_ep_open(busid, &desc) == 0;
}

/* Transfers are stopped before a task may reuse an IN buffer or a new session is armed. */
static bool stop_ep(uint8_t busid, uint8_t ep) {
    const uintptr_t USBx_BASE = USB_OTG_HS_PERIPH_BASE;
    const unsigned index = ep & 0x7fU;
    if (ep & 0x80U) USBx_DEVICE->DIEPEMPMSK &= ~(1UL << index);
    if (usbd_ep_close(busid, ep) != 0) return false;
    if (ep & 0x80U) {
        if (USBx_INEP(index)->DIEPCTL & USB_OTG_DIEPCTL_EPENA) return false;
        USBx_INEP(index)->DIEPINT = USB_OTG_DIEPINT_XFRC | USB_OTG_DIEPINT_EPDISD;
    } else {
        if (USBx_OUTEP(index)->DOEPCTL & USB_OTG_DOEPCTL_EPENA) return false;
        USBx_OUTEP(index)->DOEPINT = USB_OTG_DOEPINT_XFRC | USB_OTG_DOEPINT_EPDISD;
    }
    return true;
}

static bool open_bulk(uint8_t busid, uint8_t out, uint8_t in) {
    return open_ep(busid, out, USB_ENDPOINT_TYPE_BULK, USB_PACKET_SIZE) &&
           open_ep(busid, in, USB_ENDPOINT_TYPE_BULK, USB_PACKET_SIZE);
}

static void pause_tx(uint8_t ep) {
    const uintptr_t USBx_BASE = g_usbdev_bus[USB_BUS_ID].reg_base;
    const uint8_t idx = ep & 0x7fU;
    USBx_DEVICE->DIEPEMPMSK &= ~(1UL << idx);
    USBx_DEVICE->DAINTMSK &= ~(1UL << idx);
    USBx_INEP(idx)->DIEPCTL |= USB_OTG_DIEPCTL_SNAK;
}

static bool stop_tx(uint8_t ep) {
    const uintptr_t USBx_BASE = g_usbdev_bus[USB_BUS_ID].reg_base;
    USB_OTG_GlobalTypeDef *const usb = (USB_OTG_GlobalTypeDef *) USBx_BASE;
    const uint8_t idx = ep & 0x7fU;
    USB_OTG_INEndpointTypeDef *const in = USBx_INEP(idx);

    /* Cancel IN without resetting the PID or HALT on resume. */
    if (in->DIEPCTL & USB_OTG_DIEPCTL_EPENA) {
        if (!(in->DIEPINT & USB_OTG_DIEPINT_INEPNE)) return false;
        in->DIEPCTL |= USB_OTG_DIEPCTL_SNAK | USB_OTG_DIEPCTL_EPDIS;
        if ((in->DIEPCTL & USB_OTG_DIEPCTL_EPENA) || !(in->DIEPINT & USB_OTG_DIEPINT_EPDISD)) return false;
    }
    if (in->DIEPINT & USB_OTG_DIEPINT_EPDISD) {
        if ((usb->GRSTCTL & (USB_OTG_GRSTCTL_AHBIDL | USB_OTG_GRSTCTL_TXFFLSH)) != USB_OTG_GRSTCTL_AHBIDL)
            return false;
        usb->GRSTCTL = USB_OTG_GRSTCTL_TXFFLSH | ((uint32_t) idx << USB_OTG_GRSTCTL_TXFNUM_Pos);
        unsigned polls = 256;
        while (usb->GRSTCTL & USB_OTG_GRSTCTL_TXFFLSH) {
            if (--polls == 0) return false;
        }
    }
    in->DIEPINT = USB_OTG_DIEPINT_XFRC | USB_OTG_DIEPINT_EPDISD;
    if (in->DIEPCTL & USB_OTG_DIEPCTL_USBAEP) USBx_DEVICE->DAINTMSK |= 1UL << idx;
    return true;
}

static bool prepare_bulk(uint8_t busid, uint8_t out, uint8_t in, uint8_t event) {
    if (event == USBD_EVENT_RESET) return true;
    /* A new configuration can reuse an enabled IN endpoint with a pending FIFO interrupt. */
    const uintptr_t USBx_BASE = g_usbdev_bus[busid].reg_base;
    const unsigned idx = in & 0x7fU;
    if ((USBx_INEP(idx)->DIEPCTL & USB_OTG_DIEPCTL_EPENA) || (USBx_DEVICE->DIEPEMPMSK & (1UL << idx))) {
        pause_tx(in);
        if (!stop_tx(in)) return false;
    }
    USBx_INEP(idx)->DIEPINT = USB_OTG_DIEPINT_XFRC;
    USBx_OUTEP(out)->DOEPINT = USB_OTG_DOEPINT_XFRC;
    return event != USBD_EVENT_SET_INTERFACE || open_bulk(busid, out, in);
}

static bool restart_bulk(uint8_t busid, uint8_t out, uint8_t in) {
    const bool stopped_in = stop_ep(busid, in);
    if (!stop_ep(busid, out) || !stopped_in) return false;
    return open_bulk(busid, out, in);
}

static void retry_interface(uint8_t intf) {
    if (intf >= 8) return;
    const unsigned long state = bsp_sys_enter_critical();
    retry_mask |= (uint8_t) (1U << intf);
    bsp_sys_exit_critical(state);
}

static void cdc_event(uint8_t busid, cdc_channel_t *channel, uint8_t event) {
    channel->ready = false;
    channel->session++;
    if (event == USBD_EVENT_ERROR || event == USBD_EVENT_DISCONNECTED || event == USBD_EVENT_DEINIT) return;
    if (!prepare_bulk(busid, channel->out.ep_addr, channel->in.ep_addr, event)) {
        retry_interface((uint8_t) (2U * (channel - cdc_channels) + 1U));
        return;
    }
    cdc_reset(channel);
    if (event == USBD_EVENT_CONFIGURED || event == USBD_EVENT_SET_INTERFACE) {
        channel->rx_active = 0;
        channel->ready = usbd_ep_start_read(busid, channel->out.ep_addr,
                                            channel->rx_buffer[0], USB_PACKET_SIZE) == 0;
        if (!channel->ready) retry_interface((uint8_t) (2U * (channel - cdc_channels) + 1U));
    }
}

static void win_event(uint8_t busid, uint8_t event) {
    win_ready = false;
    winusb_session++;
    if (event == USBD_EVENT_ERROR || event == USBD_EVENT_DISCONNECTED || event == USBD_EVENT_DEINIT) return;
    if (!prepare_bulk(busid, win_out, win_in, event)) {
        retry_interface((uint8_t) (2U * active.cdc_count));
        return;
    }
    winusb_tx_state = USB_TX_IDLE;
    if (event == USBD_EVENT_CONFIGURED || event == USBD_EVENT_SET_INTERFACE) {
        winusb_rx_active = 0;
        win_ready = usbd_ep_start_read(busid, win_out, winusb_rx_buffer[0], BSP_USB_WINUSB_REQUEST_SIZE) == 0;
        if (!win_ready) retry_interface((uint8_t) (2U * active.cdc_count));
    }
}

static uint8_t msc_intf(void) {
    return (uint8_t) (2U * active.cdc_count + active.winusb);
}

static void msc_event(uint8_t busid, uint8_t event) {
    usb_msc_cancel();
    if (event == USBD_EVENT_ERROR || event == USBD_EVENT_DISCONNECTED || event == USBD_EVENT_DEINIT) return;
    if (msc_recovery != MSC_NORMAL || !prepare_bulk(busid, msc_out, msc_in, event)) {
        retry_interface(msc_intf());
        return;
    }
    if ((event == USBD_EVENT_CONFIGURED || event == USBD_EVENT_SET_INTERFACE) && !usb_msc_arm())
        retry_interface(msc_intf());
}

static bool stall_msc(void) {
    const bool in_failed = (msc_recovery & MSC_HALT_IN) && usbd_ep_set_stall(USB_BUS_ID, msc_in);
    const bool out_failed = (msc_recovery & MSC_HALT_OUT) && usbd_ep_set_stall(USB_BUS_ID, msc_out);
    return !in_failed && !out_failed;
}

void usb_msc_halt(bool restart) {
    usb_msc_cancel();
    msc_recovery = MSC_WAIT_RESET | MSC_HALT_IN | MSC_HALT_OUT;
    if (restart || !stall_msc()) retry_interface(msc_intf());
}

int usb_clear_halt(uint8_t busid, uint8_t ep) {
    const uint8_t halt = ep == msc_in ? MSC_HALT_IN : ep == msc_out ? MSC_HALT_OUT : 0;
    /* BOT 6.6.1: acknowledge an early clear without releasing either pipe. */
    if (halt && (msc_recovery & MSC_WAIT_RESET)) return 0;
    const int status = usbd_ep_clear_stall(busid, ep);
    if (status == 0 && (msc_recovery & halt)) {
        msc_recovery &= (uint8_t) ~halt;
        if (msc_recovery == MSC_NORMAL && !(retry_mask & (1U << msc_intf())) && !usb_msc_arm())
            retry_interface(msc_intf());
    }
    return status;
}

static bool msc_restart(void) {
    usb_msc_cancel();
    if (msc_recovery == MSC_NORMAL) retry_interface(msc_intf());
    else msc_recovery = MSC_HALT_IN | MSC_HALT_OUT;
    return true;
}

void usbd_msc_get_cap(uint8_t busid, uint8_t lun, uint32_t *count, uint32_t *size) {
    (void) busid;
    (void) lun;
    *count = active.disk->block_count;
    *size = 512;
}

static void interface_event(uint8_t busid, uint8_t event, void *arg) {
    if (!arg || (event != USBD_EVENT_SET_INTERFACE && event != USBD_EVENT_ERROR)) return;
    const struct usb_interface_descriptor *desc = arg;
    if (desc->bAlternateSetting != 0) return;
    const uint8_t i = desc->bInterfaceNumber;
    /* A host retry can succeed before the polling task runs. */
    const unsigned long state = bsp_sys_enter_critical();
    if (event == USBD_EVENT_ERROR) retry_mask |= (uint8_t) (1U << i);
    else retry_mask &= (uint8_t) ~(1U << i);
    bsp_sys_exit_critical(state);

    if (i < 2U * active.cdc_count) {
        if (i & 1U) cdc_event(busid, &cdc_channels[i / 2U], event);
        else if (event == USBD_EVENT_SET_INTERFACE) {
            /* There is no notification producer. Bulk data stays usable if reopening it fails. */
            const uint8_t ep = CDC_INT_EP(i / 2U);
            if (!open_ep(busid, ep, USB_ENDPOINT_TYPE_INTERRUPT, 8)) retry_interface(i);
        }
        return;
    }
    if (active.winusb && i == winusb_interface.intf_num) {
        win_event(busid, event);
        return;
    }
    if (active.disk) msc_event(busid, event);
}

static void suspend_tx(uint8_t ep, usb_tx_state_e *tx) {
    if (*tx == USB_TX_IDLE) return;
    /* Resume may precede the next poll. Stop FIFO writes and IN tokens now. */
    pause_tx(ep);
    *tx = USB_TX_STOPPING;
    cleanup = USB_STOP_TX;
}

static void event_handler(uint8_t busid, uint8_t event) {
    if (event == USBD_EVENT_SUSPEND) {
        const unsigned long state = bsp_sys_enter_critical();
        if (cleanup != USB_CLOSE_ALL) {
            for (uint8_t i = 0; i < active.cdc_count; ++i) {
                cdc_channel_t *const channel = &cdc_channels[i];
                channel->session++;
                suspend_tx(channel->in.ep_addr, &channel->tx_state);
            }
            if (active.winusb) {
                ++winusb_session;
                suspend_tx(win_in, &winusb_tx_state);
            }
        }
        bsp_sys_exit_critical(state);
        return;
    }
    if (event != USBD_EVENT_CONFIGURED && event != USBD_EVENT_ERROR &&
        event != USBD_EVENT_RESET && event != USBD_EVENT_DISCONNECTED &&
        event != USBD_EVENT_DEINIT) return;
    if (event == USBD_EVENT_CONFIGURED || event == USBD_EVENT_RESET) {
        const unsigned long state = bsp_sys_enter_critical();
        cleanup = event == USBD_EVENT_RESET ? USB_CLOSED : USB_NO_CLEANUP;
        msc_recovery = MSC_NORMAL;
        retry_mask = 0;
        bsp_sys_exit_critical(state);
    } else if (event == USBD_EVENT_ERROR || event == USBD_EVENT_DISCONNECTED) {
        const unsigned long state = bsp_sys_enter_critical();
        if (event == USBD_EVENT_DISCONNECTED) msc_recovery = MSC_NORMAL;
        else if (msc_recovery != MSC_NORMAL) retry_mask |= (uint8_t) (1U << msc_intf());
        cleanup = USB_CLOSE_ALL;
        bsp_sys_exit_critical(state);
    }
    for (uint8_t i = 0; i < active.cdc_count; ++i) cdc_event(busid, &cdc_channels[i], event);
    if (active.winusb) win_event(busid, event);
    if (active.disk) msc_event(busid, event);
}

static const uint8_t *device_descriptor_callback(uint8_t speed);
static const uint8_t *config_descriptor_callback(uint8_t speed);
static const char *string_descriptor_callback(uint8_t speed, uint8_t index);

enum { WINUSB_DESCRIPTOR_LEN = USB_SIZEOF_INTERFACE_DESC + 2 * USB_SIZEOF_ENDPOINT_DESC };
enum { WINUSB_STRING = 4, CDC_STRING_BASE = 5 };
static const uint8_t vendor_code = 0x17;
static const uint8_t win_function[] = {
    USB_MSOSV2_COMP_ID_FUNCTION_WINUSB_MULTI_DESCRIPTOR_INIT(0)
};
static uint8_t ms_os_20_descriptor[WINUSB_DESCRIPTOR_SET_HEADER_SIZE + sizeof(win_function)];
USB_MEM_ALIGNX static uint8_t bos_data[5 + USB_BOS_CAP_PLATFORM_WINUSB_DESCRIPTOR_LEN];
static struct usb_msosv2_descriptor ms_os_20 = {
    .compat_id = ms_os_20_descriptor,
    .vendor_code = vendor_code,
};
static const struct usb_bos_descriptor bos_descriptor = {
    .string = bos_data,
    .string_len = sizeof(bos_data),
};

/* Internal development VID/PID. */
static uint8_t device_descriptor[] = {
    USB_DEVICE_DESCRIPTOR_INIT(USB_2_0, 0, 0, 0, 0x0304, 0x2333, 0x0101, 1)
};
static uint8_t config_descriptor[USB_SIZEOF_CONFIG_DESC + BSP_USB_CDC_CAPACITY * CDC_ACM_DESCRIPTOR_LEN +
                                 WINUSB_DESCRIPTOR_LEN + MSC_DESCRIPTOR_LEN + 1];

static void make_descriptors(void) {
    const size_t len = USB_SIZEOF_CONFIG_DESC + active.cdc_count * CDC_ACM_DESCRIPTOR_LEN +
                       active.winusb * WINUSB_DESCRIPTOR_LEN + (active.disk ? MSC_DESCRIPTOR_LEN : 0);
    const uint8_t ifaces = 2 * active.cdc_count + active.winusb + (active.disk != NULL);
    const uint8_t header[] = { USB_CONFIG_DESCRIPTOR_INIT(len, ifaces, 1, USB_CONFIG_BUS_POWERED, 100) };
    uint8_t *p = config_descriptor;
    memcpy(p, header, sizeof(header));
    p += sizeof(header);
    for (uint8_t i = 0; i < active.cdc_count; i++) {
        const uint8_t cdc[] = {
            CDC_ACM_DESCRIPTOR_INIT(2 * i, CDC_INT_EP(i), CDC_OUT_EP(i), CDC_IN_EP(i), USB_PACKET_SIZE,
                                    CDC_STRING_BASE + i)
        };
        memcpy(p, cdc, sizeof(cdc));
        p += sizeof(cdc);
    }
    if (active.winusb) {
        const uint8_t win[] = {
            USB_INTERFACE_DESCRIPTOR_INIT(2 * active.cdc_count, 0, 2, 0xFF, 0, 0, WINUSB_STRING),
            USB_ENDPOINT_DESCRIPTOR_INIT(win_out, USB_ENDPOINT_TYPE_BULK, USB_PACKET_SIZE, 0),
            USB_ENDPOINT_DESCRIPTOR_INIT(win_in, USB_ENDPOINT_TYPE_BULK, USB_PACKET_SIZE, 0)
        };
        memcpy(p, win, sizeof(win));
        p += sizeof(win);
        /* A standalone WinUSB device advertises the compatible ID at device scope. */
        const size_t skip = ifaces == 1 ? WINUSB_FUNCTION_SUBSET_HEADER_SIZE : 0;
        const uint16_t os_len = sizeof(ms_os_20_descriptor) - skip;
        const uint8_t os_header[] = { USB_MSOSV2_COMP_ID_SET_HEADER_DESCRIPTOR_INIT(os_len) };
        uint8_t *os = ms_os_20_descriptor;
        memcpy(os, os_header, sizeof(os_header));
        os += sizeof(os_header);
        memcpy(os, win_function + skip, sizeof(win_function) - skip);
        if (!skip) os[4] = 2 * active.cdc_count; /* bFirstInterface */
        ms_os_20.compat_id_len = os_len;
        const uint8_t bos[] = {
            USB_BOS_HEADER_DESCRIPTOR_INIT(sizeof(bos_data), 1),
            USB_BOS_CAP_PLATFORM_WINUSB_DESCRIPTOR_INIT(vendor_code, os_len)
        };
        memcpy(bos_data, bos, sizeof(bos));
    }
    if (active.disk) {
        const uint8_t msc[] = { MSC_DESCRIPTOR_INIT(msc_intf(), msc_out, msc_in, USB_PACKET_SIZE, 0) };
        memcpy(p, msc, sizeof(msc));
        p += sizeof(msc);
    }
    *p = 0;
    device_descriptor[2] = active.winusb ? (USB_2_1 & 0xffU) : 0;
    device_descriptor[4] = active.cdc_count ? 0xEF : 0;
    device_descriptor[5] = active.cdc_count ? 0x02 : 0;
    device_descriptor[6] = active.cdc_count ? 0x01 : 0;
    /* Windows caches OS descriptors by VID/PID/revision across device instances. */
    const bool legacy = active.cdc_count == 1 && active.winusb && !active.disk;
    device_descriptor[12] = legacy ? 1 : (active.cdc_count << 4) | (active.winusb << 1) | (active.disk != NULL);
    device_descriptor[13] = legacy ? 1 : 2;
}

static const uint8_t *device_descriptor_callback(uint8_t speed) {
    (void) speed;
    return device_descriptor;
}

static const uint8_t *config_descriptor_callback(uint8_t speed) {
    (void) speed;
    return config_descriptor;
}

static const char *string_descriptor_callback(uint8_t speed, uint8_t index) {
    (void) speed;
    switch (index) {
        case 0: return "\x09\x04";
        case 1: return "RoboMaster 304";
        case 2: return "trobot";
        case 3: return serial_number;
        case WINUSB_STRING:
            if (!active.winusb) return NULL;
            return active.winusb_name ? active.winusb_name : "trobot winusb";
        default:
            index -= CDC_STRING_BASE;
            if (index >= active.cdc_count) return NULL;
            return active.cdc_name[index] ? active.cdc_name[index] : "trobot cdc";
    }
}

static struct usb_descriptor descriptor = {
    .device_descriptor_callback = device_descriptor_callback,
    .config_descriptor_callback = config_descriptor_callback,
    .string_descriptor_callback = string_descriptor_callback,
};

static bool rearm_interface(uint8_t intf);

static int win_request(uint8_t busid, struct usb_setup_packet *setup, uint8_t **data, uint32_t *len) {
    (void) data;
    (void) len;
    const uint8_t intf = winusb_interface.intf_num;
    if (setup->bmRequestType != 0x41 || setup->bRequest != 0x52 || setup->wIndex != intf ||
        setup->wValue || setup->wLength || !usb_device_is_configured(busid)) return -1;

    ++winusb_session;
    if (!rearm_interface(intf)) {
        retry_interface(intf);
        return -1;
    }
    retry_mask &= (uint8_t) ~(1U << intf);
    return 0;
}

bsp_status_t bsp_usb_init(const bsp_usb_config_t *config) {
    if (config == NULL || config->cdc_count > BSP_USB_CDC_CAPACITY ||
        (config->disk && (!config->disk->read || !config->disk->block_count))) return BSP_STATUS_ERROR;
    if (initialized) {
        if (config->cdc_count != active.cdc_count || config->winusb != active.winusb ||
            config->disk != active.disk || config->winusb_name != active.winusb_name) return BSP_STATUS_BUSY;
        for (uint8_t i = 0; i < active.cdc_count; ++i) {
            if (config->cdc_name[i] != active.cdc_name[i]) return BSP_STATUS_BUSY;
        }
        return BSP_STATUS_OK;
    }
    if (!config->disk && (config->cdc_count || config->winusb)) {
        const bsp_status_t status = bsp_recovery_init();
        if (status != BSP_STATUS_OK) return status;
    }
    active = *config;
    if (!active.cdc_count && !active.winusb && !active.disk) {
        initialized = true;
        return BSP_STATUS_OK;
    }

    /* Keep the established Windows pipes for the original composite device. */
    const bool legacy = active.cdc_count == 1 && active.winusb && !active.disk;
    cdc_out_base = legacy ? 2 : 1;
    cdc_int_base = legacy ? 0x83 : 0x82;
    win_out = legacy ? 5 : 1 + active.cdc_count;
    win_in = legacy ? 0x84 : 0x81 + 2 * active.cdc_count;
    msc_out = 1 + active.cdc_count + active.winusb;
    msc_in = 0x81 + 2 * active.cdc_count + active.winusb;
    last_in = legacy ? 4 : 2 * active.cdc_count + active.winusb + (active.disk != NULL);
    last_ep = last_in;
    if (active.winusb && (win_out & 0x7fU) > last_ep) last_ep = win_out & 0x7fU;
    if (active.disk && (msc_out & 0x7fU) > last_ep) last_ep = msc_out & 0x7fU;

    /* Inspect reset FIFO depths before CherryUSB programs them or enables the USB IRQ. */
    __HAL_RCC_USB_OTG_HS_CLK_ENABLE();
    __HAL_RCC_USB_OTG_HS_FORCE_RESET();
    __HAL_RCC_USB_OTG_HS_RELEASE_RESET();
    if (!validate_fifo()) {
        __HAL_RCC_USB_OTG_HS_CLK_DISABLE();
        return BSP_STATUS_ERROR;
    }
    make_serial_number();
    make_descriptors();
    descriptor.msosv2_descriptor = active.winusb ? &ms_os_20 : NULL;
    descriptor.bos_descriptor = active.winusb ? &bos_descriptor : NULL;

    usbd_desc_register(USB_BUS_ID, &descriptor);
    for (uint8_t index = 0; index < active.cdc_count; index++) {
        cdc_channel_t *const channel = &cdc_channels[index];
        channel->line_coding = (struct cdc_line_coding) { 115200, 0, 0, 8 };
        channel->out = (struct usbd_endpoint) {
            .ep_addr = CDC_OUT_EP(index),
            .ep_cb = cdc_out_callback,
        };
        channel->in = (struct usbd_endpoint) {
            .ep_addr = CDC_IN_EP(index),
            .ep_cb = cdc_in_callback,
        };
        usbd_add_interface(USB_BUS_ID, usbd_cdc_acm_init_intf(USB_BUS_ID, &channel->control));
        usbd_add_interface(USB_BUS_ID, usbd_cdc_acm_init_intf(USB_BUS_ID, &channel->data));
        channel->control.notify_handler = interface_event;
        channel->data.notify_handler = interface_event;
        usbd_add_endpoint(USB_BUS_ID, &channel->out);
        usbd_add_endpoint(USB_BUS_ID, &channel->in);
    }
    if (active.winusb) {
        winusb_out.ep_addr = win_out;
        winusb_in.ep_addr = win_in;
        winusb_interface.notify_handler = interface_event;
        winusb_interface.vendor_handler = win_request;
        usbd_add_interface(USB_BUS_ID, &winusb_interface);
        usbd_add_endpoint(USB_BUS_ID, &winusb_out);
        usbd_add_endpoint(USB_BUS_ID, &winusb_in);
    }
    if (active.disk) usb_msc_attach(active.disk, msc_out, msc_in, interface_event, msc_restart);
    if (usbd_initialize(USB_BUS_ID, USB_OTG_HS_PERIPH_BASE, event_handler) != 0) {
        (void) usbd_deinitialize(USB_BUS_ID);
        return BSP_STATUS_ERROR;
    }
    initialized = true;
    return BSP_STATUS_OK;
}

bool bsp_usb_is_configured(void) {
    const unsigned long state = bsp_sys_enter_critical();
    const bool result = initialized && cleanup == USB_NO_CLEANUP && retry_mask == 0 &&
                        usb_device_is_configured(USB_BUS_ID) && !usb_device_is_suspend(USB_BUS_ID);
    bsp_sys_exit_critical(state);
    return result;
}

uint8_t bsp_usb_cdc_count(void) {
    return initialized ? active.cdc_count : 0;
}

uint32_t bsp_cdc_session(uint8_t index) {
    if (index >= BSP_USB_CDC_CAPACITY) return 0;
    const unsigned long state = bsp_sys_enter_critical();
    const uint32_t session = cdc_channels[index].session;
    bsp_sys_exit_critical(state);
    return session;
}

bsp_status_t bsp_cdc_send(uint8_t index, const uint8_t *data, size_t len) {
    if (index >= BSP_USB_CDC_CAPACITY || data == NULL || len == 0 || len > BSP_SERIAL_BUFFER_SIZE) {
        return BSP_STATUS_ERROR;
    }
    cdc_channel_t *const channel = &cdc_channels[index];
    bsp_status_t status = BSP_STATUS_OK;
    const unsigned long state = bsp_sys_enter_critical();
    if (!channel->ready || channel->tx_state == USB_TX_STOPPING ||
        !usb_device_is_configured(USB_BUS_ID) || usb_device_is_suspend(USB_BUS_ID)) {
        status = BSP_STATUS_OFFLINE;
    } else if (channel->tx_state == USB_TX_IDLE) {
        memcpy(channel->tx_buffer, data, len);
        channel->tx_length = (uint16_t) len;
        if (cdc_start_write(channel) == 0) channel->tx_state = USB_TX_ACTIVE;
        else status = BSP_STATUS_ERROR;
    } else if (!bsp_frame_ring_push(&channel->tx_queue, data, (uint16_t) len)) {
        status = BSP_STATUS_BUSY;
    }
    bsp_sys_exit_critical(state);
    return status;
}

bsp_status_t bsp_cdc_set_callback(uint8_t index, bsp_serial_callback_t callback) {
    if (index >= BSP_USB_CDC_CAPACITY || callback == NULL) return BSP_STATUS_ERROR;
    const unsigned long state = bsp_sys_enter_critical();
    if (cdc_channels[index].callback != NULL) {
        bsp_sys_exit_critical(state);
        return BSP_STATUS_BUSY;
    }
    cdc_channels[index].callback = callback;
    bsp_sys_exit_critical(state);
    return BSP_STATUS_OK;
}

void bsp_usb_cdc_set_tx_callback(uint8_t index, bsp_usb_tx_callback_t callback) {
    if (index >= BSP_USB_CDC_CAPACITY) return;
    const unsigned long state = bsp_sys_enter_critical();
    cdc_channels[index].tx_callback = callback;
    bsp_sys_exit_critical(state);
}

bsp_status_t bsp_usb_cdc_send(const uint8_t *data, uint16_t len) {
    return bsp_cdc_send(0, data, len);
}

bsp_status_t bsp_usb_cdc_printf(const char *fmt, ...) {
    if (fmt == NULL) return BSP_STATUS_ERROR;
    va_list args;
    va_start(args, fmt);
    uint8_t buffer[BSP_USB_CDC_BUFFER_SIZE];
    const int len = vsnprintf((char *) buffer, sizeof(buffer), fmt, args);
    va_end(args);
    if (len <= 0) return BSP_STATUS_ERROR;
    return bsp_usb_cdc_send(buffer, len < (int) sizeof(buffer) ? (uint16_t) len : sizeof(buffer) - 1U);
}

bsp_status_t bsp_usb_winusb_send(const uint8_t *data, uint16_t len) {
    if (!len) return BSP_STATUS_ERROR;
    return bsp_usb_winusb_write(data, len, true);
}

bsp_status_t bsp_usb_winusb_write(const uint8_t *data, uint16_t len, bool end) {
    if (len == 0) {
        if (data != NULL || !end) return BSP_STATUS_ERROR;
    } else if (data == NULL || len > BSP_USB_WINUSB_RESPONSE_SIZE || ((uintptr_t) data & 3U) != 0U) {
        return BSP_STATUS_ERROR;
    }
    const unsigned long state = bsp_sys_enter_critical();
    if (!win_ready || winusb_tx_state == USB_TX_STOPPING ||
        !usb_device_is_configured(USB_BUS_ID) || usb_device_is_suspend(USB_BUS_ID)) {
        bsp_sys_exit_critical(state);
        return BSP_STATUS_OFFLINE;
    }
    if (winusb_tx_state != USB_TX_IDLE) {
        bsp_sys_exit_critical(state);
        return BSP_STATUS_BUSY;
    }
    if (usbd_ep_start_write(USB_BUS_ID, win_in, data, len) != 0) {
        bsp_sys_exit_critical(state);
        return BSP_STATUS_ERROR;
    }
    winusb_zlp = end && len && len % USB_PACKET_SIZE == 0;
    winusb_tx_state = USB_TX_ACTIVE;
    bsp_sys_exit_critical(state);
    return BSP_STATUS_OK;
}

bool bsp_usb_winusb_tx_busy(void) {
    const unsigned long state = bsp_sys_enter_critical();
    const bool result = winusb_tx_state != USB_TX_IDLE;
    bsp_sys_exit_critical(state);
    return result;
}

bsp_status_t bsp_usb_winusb_set_callback(bsp_usb_winusb_callback_t callback) {
    if (callback == NULL) return BSP_STATUS_ERROR;
    if (initialized && !active.winusb) return BSP_STATUS_OFFLINE;
    const unsigned long state = bsp_sys_enter_critical();
    winusb_callback = callback;
    bsp_sys_exit_critical(state);
    return BSP_STATUS_OK;
}

void bsp_usb_winusb_set_tx_callback(bsp_usb_tx_callback_t callback) {
    const unsigned long state = bsp_sys_enter_critical();
    winusb_tx_callback = callback;
    bsp_sys_exit_critical(state);
}

uint32_t bsp_usb_winusb_session(void) {
    const unsigned long state = bsp_sys_enter_critical();
    const uint32_t session = winusb_session;
    bsp_sys_exit_critical(state);
    return session;
}

const char *bsp_usb_serial_number(void) {
    return serial_number;
}

static bool close_endpoints(bool keep_msc) {
    bool closed = true;
    for (uint8_t ep = 1; ep <= last_ep; ++ep) {
        const uint8_t in = ep | 0x80U;
        if ((!keep_msc || ep != msc_out) && !stop_ep(USB_BUS_ID, ep)) closed = false;
        if ((!keep_msc || in != msc_in) && !stop_ep(USB_BUS_ID, in)) closed = false;
    }
    return closed;
}

static bool rearm_interface(uint8_t intf) {
    if (intf < 2U * active.cdc_count) {
        if (intf & 1U) {
            cdc_channel_t *const channel = &cdc_channels[intf / 2U];
            channel->ready = false;
            if (!restart_bulk(USB_BUS_ID, channel->out.ep_addr, channel->in.ep_addr)) return false;
            cdc_reset(channel);
            channel->rx_active = 0;
            channel->ready = usbd_ep_start_read(USB_BUS_ID, channel->out.ep_addr,
                                                channel->rx_buffer[0], USB_PACKET_SIZE) == 0;
            return channel->ready;
        }
        const uint8_t ep = CDC_INT_EP(intf / 2U);
        return stop_ep(USB_BUS_ID, ep) &&
               open_ep(USB_BUS_ID, ep, USB_ENDPOINT_TYPE_INTERRUPT, 8);
    }
    if (active.winusb && intf == 2U * active.cdc_count) {
        win_ready = false;
        if (!restart_bulk(USB_BUS_ID, win_out, win_in)) return false;
        winusb_tx_state = USB_TX_IDLE;
        winusb_rx_active = 0;
        win_ready = usbd_ep_start_read(USB_BUS_ID, win_out, winusb_rx_buffer[0],
                                       BSP_USB_WINUSB_REQUEST_SIZE) == 0;
        return win_ready;
    }
    if (active.disk && intf == msc_intf()) {
        usb_msc_cancel();
        if (!restart_bulk(USB_BUS_ID, msc_out, msc_in)) return false;
        return msc_recovery == MSC_NORMAL ? usb_msc_arm() : stall_msc();
    }
    return true;
}

void usb_poll_endpoints(bool from_timer) {
    if (cleanup == USB_CLOSED || !initialized || (from_timer && active.disk) || bsp_sys_in_isr()) return;

    /* Mask both OTG_HS IRQ (priority 5) and preempting tasks touching shared DWC2 registers. */
    const unsigned long state = bsp_sys_enter_critical();
    const bool configured = usb_device_is_configured(USB_BUS_ID);

    /* SET_CONFIGURATION(0) may clear the configuration without a disconnect event. */
    if (!configured && (cleanup == USB_NO_CLEANUP || cleanup == USB_STOP_TX))
        event_handler(USB_BUS_ID, USBD_EVENT_DISCONNECTED);

    if (cleanup == USB_STOP_TX) {
        cleanup = USB_NO_CLEANUP;
        for (uint8_t i = 0; i < active.cdc_count; ++i) {
            cdc_channel_t *const channel = &cdc_channels[i];
            if (channel->tx_state != USB_TX_STOPPING) continue;
            if (stop_tx(channel->in.ep_addr)) cdc_reset(channel);
            else cleanup = USB_STOP_TX;
        }
        if (winusb_tx_state == USB_TX_STOPPING) {
            if (stop_tx(win_in)) winusb_tx_state = USB_TX_IDLE;
            else cleanup = USB_STOP_TX;
        }
    } else if (cleanup == USB_CLOSE_ALL) {
        const bool keep_msc = msc_recovery != MSC_NORMAL && !(retry_mask & (1U << msc_intf()));
        if (close_endpoints(keep_msc)) {
            for (uint8_t i = 0; i < active.cdc_count; ++i) cdc_reset(&cdc_channels[i]);
            if (active.winusb) winusb_tx_state = USB_TX_IDLE;
            if (active.disk) usb_msc_cancel();
            cleanup = configured ? USB_NO_CLEANUP : USB_CLOSED;
            retry_mask = 0;
            if (configured) {
                const uint8_t count = msc_intf() + (active.disk && !keep_msc);
                retry_mask = (uint8_t) ((1U << count) - 1U);
            }
        }
    }

    if (retry_mask && cleanup != USB_CLOSE_ALL && configured && !usb_device_is_suspend(USB_BUS_ID)) {
        const uint8_t pending = retry_mask;
        retry_mask = 0;
        for (uint8_t intf = 0; intf < 8; ++intf) {
            if ((pending & (1U << intf)) && !rearm_interface(intf))
                retry_mask |= (uint8_t) (1U << intf);
        }
    }

    bsp_sys_exit_critical(state);
}

void dwc2_get_user_fifo_config(uint32_t reg_base, struct usb_dwc2_user_fifo_config *config) {
    (void) reg_base;
    *config = (struct usb_dwc2_user_fifo_config) { .device_rx_fifo_size = USB_RX_FIFO_WORDS };
    for (uint8_t ep = 0; ep <= last_in; ep++) config->device_tx_fifo_size[ep] = tx_fifo_words(ep);
}

void usbd_cdc_acm_set_line_coding(uint8_t busid, uint8_t intf, struct cdc_line_coding *coding) {
    (void) busid;
    cdc_channels[intf / 2U].line_coding = *coding;
}

void usbd_cdc_acm_get_line_coding(uint8_t busid, uint8_t intf, struct cdc_line_coding *coding) {
    (void) busid;
    *coding = cdc_channels[intf / 2U].line_coding;
}
