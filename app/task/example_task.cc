#include "utils/os.h"

#ifdef TROBOT_BRIDGE
#include <cmath>

#include "bridge/bridge.h"
#include "bsp/time.h"
#include "utils/vofa.h"

namespace {
    struct test_data {
        float a;
        float b;
        float c;
    };
    struct rx_test_t {
        int32_t ctrl;
    };
    TR_SCHEMA(rx_test_t, ctrl);
    TR_SCHEMA(test_data, a, b, c);
    bridge::sender <test_data> test("test");
    bridge::receiver <rx_test_t> rx_test("rx_test");
}
#endif

[[noreturn]] void example_task(void *) {
    for (;;) {
#ifdef TROBOT_BRIDGE
#ifndef TROBOT_BRIDGE_PORT_CDC
        const auto sample = rx_test.snapshot();
        vofa::send(sample.valid ? sample.data.ctrl : 0);
#endif
        if (test.subscribed()) {
            const float phase = bsp_time_get_ms() * 0.001f;
            test.send({std::sin(phase), std::cos(phase), std::tan(phase)});
        }
#endif
        os::task::sleep(1);
    }
}
