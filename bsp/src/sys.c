//
// Created by fish on 2026/1/8.
//

#include "bsp/sys.h"
#include "bsp/def.h"
#include "bsp/ram_domain.h"

#include <reent.h>
#include <stdbool.h>
#include <string.h>

#include "main.h"

#include "FreeRTOS.h"
#include "task.h"

extern uint8_t _sdtcm_bss[], _edtcm_bss[];
extern uint8_t _sdma_buf[], _edma_buf[];

void bsp_ram_domain_init(void) {
    static bool initialized;
    if (initialized) return;
    const unsigned long state = bsp_sys_enter_critical();
    if (!initialized) {
        __HAL_RCC_D2SRAM1_CLK_ENABLE();
        __HAL_RCC_D2SRAM2_CLK_ENABLE();
        memset(_sdtcm_bss, 0, (size_t) (_edtcm_bss - _sdtcm_bss));
        memset(_sdma_buf, 0, (size_t) (_edma_buf - _sdma_buf));
        initialized = true;
    }
    bsp_sys_exit_critical(state);
}

void __assert_func(const char *file, int line, const char *func, const char *failedexpr) {
    (void) func;
    bsp_assert_failed(failedexpr != NULL ? failedexpr : "assert", file != NULL ? file : "", line);
}

uint8_t bsp_sys_in_isr(void) {
    uint32_t result;
    __asm__ volatile("MRS %0, ipsr" : "=r"(result));
    return result != 0U ? 1U : 0U;
}

void bsp_sys_reset(void) {
    __set_FAULTMASK(1);
    NVIC_SystemReset();
}

UBaseType_t bsp_sys_enter_critical(void) {
    if (bsp_sys_in_isr()) return taskENTER_CRITICAL_FROM_ISR();
    taskENTER_CRITICAL();
    return 0;
}

void bsp_sys_exit_critical(UBaseType_t state) {
    if (bsp_sys_in_isr()) taskEXIT_CRITICAL_FROM_ISR(state);
    else taskEXIT_CRITICAL();
}

void __malloc_lock(struct _reent *reent) {
    (void) reent;
    if (!bsp_sys_in_isr() && xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
        vTaskSuspendAll();
    }
}

void __malloc_unlock(struct _reent *reent) {
    (void) reent;
    if (!bsp_sys_in_isr() && xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
        (void) xTaskResumeAll();
    }
}
