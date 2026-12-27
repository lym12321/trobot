//
// Created by fish on 2025/9/24.
//

#include "bsp/bsp.h"

#include "bsp/flash.h"
#include "bsp/can.h"
#include "bsp/def.h"
#include "bsp/imu.h"
#include "bsp/led.h"
#include "bsp/buzzer.h"

#include "iwdg.h"
#include "main.h"
#include "bsp/usb.h"
#include "bsp/adc.h"

#include "segger/trace.h"
#include "bsp/ram_domain.h"
#include "bsp/recovery.h"
#include "bsp/sys.h"
#include "timers.h"

static void recover(TimerHandle_t timer) {
    (void) timer;
    uart_retry_rx();
    usb_poll_endpoints(true);
}

bsp_status_t bsp_recovery_init(void) {
    static StaticTimer_t storage;
    static enum { STOPPED, STARTING, STARTED } state;

    if (bsp_sys_in_isr()) return BSP_STATUS_ERROR;
    unsigned long lock = bsp_sys_enter_critical();
    if (state != STOPPED) {
        const bsp_status_t status = state == STARTED ? BSP_STATUS_OK : BSP_STATUS_BUSY;
        bsp_sys_exit_critical(lock);
        return status;
    }
    state = STARTING;
    bsp_sys_exit_critical(lock);

    /* The timer task must be able to drain a full command queue. */
    TimerHandle_t timer = xTimerCreateStatic("bsp", pdMS_TO_TICKS(5), pdTRUE, NULL, recover, &storage);
    const bool started = timer != NULL && xTimerStart(timer, portMAX_DELAY) == pdPASS;
    lock = bsp_sys_enter_critical();
    state = started ? STARTED : STOPPED;
    bsp_sys_exit_critical(lock);
    return started ? BSP_STATUS_OK : BSP_STATUS_ERROR;
}

void bsp_iwdg_refresh() {
    HAL_IWDG_Refresh(&hiwdg1);
}

static const char *volatile assert_expr;
static const char *volatile assert_file;
static volatile int assert_line;

void bsp_assert_failed(const char *expr, const char *file, int line) {
    assert_expr = expr;
    assert_file = file;
    assert_line = line;

    __disable_irq();
    bsp_led_set(255, 0, 0);

    if (CoreDebug->DHCSR & CoreDebug_DHCSR_C_DEBUGEN_Msk) {
        __asm volatile("bkpt 0");
    }

    for (;;) __asm volatile("nop");
}

bool bsp_user_key_pressed(void) {
    return HAL_GPIO_ReadPin(KEY_GPIO_Port, KEY_Pin) == GPIO_PIN_RESET;
}

uint32_t bsp_hw_init(const bsp_usb_config_t *usb) {
    bsp_ram_domain_init();
    bsp_segger_trace_init();

    uint32_t failed = 0;
    if (bsp_led_init() != BSP_STATUS_OK) failed |= BSP_HW_LED;
    if (bsp_flash_init() != BSP_STATUS_OK) failed |= BSP_HW_FLASH;
    if (bsp_usb_init(usb) != BSP_STATUS_OK) failed |= BSP_HW_USB;
    if (bsp_can_init(E_CAN_1) != BSP_STATUS_OK) failed |= BSP_HW_CAN_1;
    if (bsp_can_init(E_CAN_2) != BSP_STATUS_OK) failed |= BSP_HW_CAN_2;
    if (bsp_can_init(E_CAN_3) != BSP_STATUS_OK) failed |= BSP_HW_CAN_3;
    if (bsp_imu_init() != BSP_STATUS_OK) failed |= BSP_HW_IMU;
    if (bsp_adc_init() != BSP_STATUS_OK) failed |= BSP_HW_ADC;
    if (bsp_buzzer_init() != BSP_STATUS_OK) failed |= BSP_HW_BUZZER;
    return failed;
}
