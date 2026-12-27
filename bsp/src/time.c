//
// Created by fish on 2025/9/13.
//

#include "bsp/time.h"

#include "main.h"
#include "bsp/sys.h"
#include "FreeRTOS.h"
#include "task.h"

static void dwt_ensure_enabled(void) {
    if ((CoreDebug->DEMCR & CoreDebug_DEMCR_TRCENA_Msk) == 0U) {
        CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    }
    if ((DWT->CTRL & DWT_CTRL_CYCCNTENA_Msk) == 0U) {
        DWT->CYCCNT = 0;
        DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
    }
}

uint32_t bsp_time_get_ms(void) {
    return (uint32_t) ((uint64_t) xTaskGetTickCount() * portTICK_PERIOD_MS);
}

uint32_t bsp_time_get_ms_isr(void) {
    return (uint32_t) ((uint64_t) xTaskGetTickCountFromISR() * portTICK_PERIOD_MS);
}

uint64_t bsp_time_get_us(void) {
    const uint32_t load = SysTick->LOAD;
    if (load == 0U) {
        return (uint64_t) HAL_GetTick() * 1000ULL;
    }

    const unsigned long state = bsp_sys_enter_critical();
    uint32_t ticks = bsp_sys_in_isr() ? xTaskGetTickCountFromISR() : xTaskGetTickCount();
    uint32_t val = SysTick->VAL;
    if ((SCB->ICSR & SCB_ICSR_PENDSTSET_Msk) != 0U) {
        val = SysTick->VAL;
        /* The pending bit means this tick has elapsed while its handler is masked.
         * Do not infer the wrap from VAL: it can cross half-period between reads. */
        ticks++;
    }
    bsp_sys_exit_critical(state);

    const uint64_t period_us = (uint64_t) portTICK_PERIOD_MS * 1000ULL;
    const uint64_t elapsed_cycles = (uint64_t) (load - val);
    const uint64_t frac_us = (elapsed_cycles * period_us) / ((uint64_t) load + 1ULL);
    return (uint64_t) ticks * period_us + frac_us;
}

void bsp_time_delay(uint32_t ms) {
    if (ms == 0U) {
        vTaskDelay(0);
        return;
    }
    const uint64_t ticks = ((uint64_t) ms * (uint64_t) configTICK_RATE_HZ + 999ULL) / 1000ULL;
    uint64_t remaining = ticks == 0ULL ? 1ULL : ticks;
    while (remaining > 0ULL) {
        const TickType_t chunk = remaining > (uint64_t) (portMAX_DELAY - 1U)
            ? (portMAX_DELAY - 1U)
            : (TickType_t) remaining;
        vTaskDelay(chunk);
        remaining -= chunk;
    }
}

void bsp_time_delay_us(uint32_t us) {
    if (us == 0U) return;
    dwt_ensure_enabled();

    const uint32_t cycles_per_us = SystemCoreClock / 1000000U;
    if (cycles_per_us == 0U) return;

    uint64_t remaining_cycles = (uint64_t) us * (uint64_t) cycles_per_us;
    uint32_t last = DWT->CYCCNT;
    while (remaining_cycles > 0ULL) {
        const uint32_t now = DWT->CYCCNT;
        const uint32_t elapsed = now - last;
        last = now;
        if ((uint64_t) elapsed >= remaining_cycles) break;
        remaining_cycles -= elapsed;
    }
}

void bsp_dwt_init(void) {
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
}

uint32_t bsp_dwt_get(void) {
    return DWT->CYCCNT;
}
