//
// Created by fish on 2025/9/13.
//

#include "ports.h"
#include "bsp/bsp.h"
#include "bsp/imu.h"
#include "bsp/led.h"
#include "bsp/time.h"

#include "bsp/buzzer.h"
#include "ins/ins.h"
#include "music/music.h"
#include "utils/log_disk.h"
#include "utils/logger.h"
#include "utils/os.h"
#include "utils/terminal.h"

extern void example_task(void *args);

static void init_app() {
    BSP_ASSERT(os::task::create(example_task, nullptr, "example_task", 512, os::task::Priority::HIGH));
}

[[noreturn]] static void serve_log_disk() {
    bsp_usb_config_t usb{};
    usb.cdc_count = 1;
    usb.disk = logger::prepare_log_disk();
    const bool usb_ok = bsp_usb_init(&usb) == BSP_STATUS_OK;
    if (bsp_led_init() == BSP_STATUS_OK) {
        bsp_led_set(usb_ok ? 0 : 50, 0, usb_ok ? 50 : 0);
    }
    bsp_buzzer_flash(4500, 0.2f, 100);
    for (;;) {
        bsp_usb_poll();
        bsp_iwdg_refresh();
        os::task::sleep(1);
    }
}

static bool init_hardware() {
    const uint32_t failed = bsp_hw_init(&app::usb);
    if ((failed & BSP_HW_IMU) == 0) return failed == 0;

    constexpr uint32_t imu_retry_limit = 3;
    constexpr uint32_t imu_retry_delay_ms = 500;
    for (uint32_t attempt = 0; attempt < imu_retry_limit; ++attempt) {
        if (bsp_imu_init() == BSP_STATUS_OK) return (failed & ~BSP_HW_IMU) == 0;
        bsp_led_set(50, 0, 0);
        if (attempt + 1 < imu_retry_limit) {
            bsp_iwdg_refresh();
            os::task::sleep(imu_retry_delay_ms);
        }
    }
    for (;;) os::task::sleep(100);
}

static void init_components() {
    logger::init_flash(logger::WARNING);
    // logger::init(E_UART_1, logger::INFO);

    ins::init();
    // music::init();

    // terminal::init(E_UART_1);
    // logger::register_terminal_commands();
    // ins::register_terminal_commands();
    // music::register_terminal_commands();

    app::init_bridge();

    while (!ins::ready()) {
        if (ins::calibration_status().state == ins::calibration_state_e::FAILED) {
            bsp_led_set(50, 0, 0);
            for (;;) os::task::sleep(100);
        }
        bsp_iwdg_refresh();
        os::task::sleep(5);
    }
}

static void led_ctrl() {
    bsp_led_set_hsv(static_cast<float>(bsp_time_get_ms() % 3000) / 3000.0f, 1.0f, 0.3f);
}

extern "C" [[noreturn]] void app_entrance(void *args) {
    if (bsp_user_key_pressed()) {
        os::task::sleep(10);
        if (bsp_user_key_pressed()) serve_log_disk();
    }

    const bool hw_ready = init_hardware();

    bsp_led_set(hw_ready ? 0 : 50, 0, 0);
    bsp_buzzer_flash(4500, 0.2f, 100);
    bsp_time_delay(100);

    init_components();

    if (hw_ready) bsp_led_set(0, 50, 0);
    bsp_buzzer_flash(4500, 0.2f, 75);
    bsp_time_delay(50);
    bsp_buzzer_flash(4500, 0.2f, 75);

    init_app();

    for (;;) {
        if (hw_ready) led_ctrl();
        bsp_iwdg_refresh();
        os::task::sleep(5);
    }
}
