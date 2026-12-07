//
// Created by fish on 2025/9/26.
//

#include "bsp/rng.h"

#include "FreeRTOS.h"
#include "semphr.h"
#include "bsp/sys.h"
#include "rng.h"

static StaticSemaphore_t rng_mutex_buf;
static SemaphoreHandle_t rng_mutex;

bsp_status_t bsp_rng_random(int l, int r, int *result) {
    if (bsp_sys_in_isr() || l > r || result == NULL) return BSP_STATUS_ERROR;

    if (rng_mutex == NULL) {
        vTaskSuspendAll();
        if (rng_mutex == NULL) {
            rng_mutex = xSemaphoreCreateMutexStatic(&rng_mutex_buf);
        }
        (void) xTaskResumeAll();
    }

    if (xSemaphoreTake(rng_mutex, portMAX_DELAY) != pdTRUE) return BSP_STATUS_BUSY;
    uint32_t rng = 0;
    const bsp_status_t status = bsp_status_from_hal(HAL_RNG_GenerateRandomNumber(&hrng, &rng));
    (void) xSemaphoreGive(rng_mutex);

    if (status != BSP_STATUS_OK) return status;
    const uint64_t span = (uint64_t) ((int64_t) r - l) + 1;
    *result = (int) ((int64_t) l + rng % span);
    return BSP_STATUS_OK;
}
