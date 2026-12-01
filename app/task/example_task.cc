#include <string>

#include "utils/vofa.h"
#include "bsp/serial.h"
#include "bsp/time.h"
#include "bsp/uart.h"
#include "controller/pid.h"
#include "utils/logger.h"
#include "utils/os.h"

#include "motor/dji.h"

motor::dji test("test", motor::dji::M3508, {.id = 4, .port = E_CAN_1, .mode = motor::dji::CURRENT});

float target = 0;

controller::pid speed(1000, 10, 0, 10000, 16384);

[[noreturn]] void example_task(void *) {
    logger::info("Example task started.");

    test.init();

    bsp_serial_set_callback(E_USB_CDC_0, [](bsp_serial_t, const uint8_t *data, size_t len) {
        // bsp_serial_send_async(E_USB_CDC_0, data, len);
        target = std::stof(std::string(data, data + len));
    });

    for (;;) {
        // logger::info("ts: %d", bsp_time_get_ms());
        auto st = test.state();
        auto outp = speed(st.speed, target);

        test.update(outp);
        vofa::send(E_USB_CDC_0, target, st.angle, st.speed, outp);
        os::task::sleep(1);
    }
}
