//
// Created by fish on 2025/9/22.
//

#include "bsp/tim.h"

#include <math.h>
#include <stdbool.h>

static uint32_t tim_clock_hz(const TIM_TypeDef *inst) {
    const bool apb2 = inst == TIM1 || inst == TIM8 ||
                      inst == TIM15 || inst == TIM16 || inst == TIM17;
    const uint64_t hclk = HAL_RCC_GetHCLKFreq();
    const uint64_t pclk = apb2 ? HAL_RCC_GetPCLK2Freq() : HAL_RCC_GetPCLK1Freq();
    const uint64_t mult = (RCC->CFGR & RCC_CFGR_TIMPRE) != 0U ? 4ULL : 2ULL;
    const uint64_t clk = pclk * mult;
    return (uint32_t) (clk > hclk ? hclk : clk);
}

bsp_status_t bsp_tim_set(TIM_HandleTypeDef *device, uint32_t period, uint32_t prescaler) {
    if (device == NULL || prescaler > UINT16_MAX ||
        (!IS_TIM_32B_COUNTER_INSTANCE(device->Instance) && period > UINT16_MAX)) {
        return BSP_STATUS_ERROR;
    }

    /* Update PSC/ARR directly to preserve registered HAL callbacks, MSP/DMA, and run state. */
    const uint32_t uie = READ_BIT(device->Instance->DIER, TIM_DIER_UIE);
    CLEAR_BIT(device->Instance->DIER, TIM_DIER_UIE);
    __HAL_TIM_SET_PRESCALER(device, prescaler);
    __HAL_TIM_SET_AUTORELOAD(device, period);
    device->Init.Period = period;
    device->Init.Prescaler = prescaler;
    device->Instance->EGR = TIM_EGR_UG;
    __HAL_TIM_CLEAR_FLAG(device, TIM_FLAG_UPDATE);
    if (uie != 0U) {
        SET_BIT(device->Instance->DIER, TIM_DIER_UIE);
    }
    return BSP_STATUS_OK;
}

// usage: bsp_tim_config(&htim1, 1000);
bsp_status_t bsp_tim_config(TIM_HandleTypeDef *device, float p) {
    if (device == NULL || !isfinite(p) || p <= 0) return BSP_STATUS_ERROR;
    const uint32_t clk_hz = tim_clock_hz(device->Instance);
    if (clk_hz == 0U) return BSP_STATUS_ERROR;
    double t = (double) clk_hz / (double) p, period_limit = 0;
    if (IS_TIM_32B_COUNTER_INSTANCE(device->Instance)) {
        period_limit = (1ll << 32);
    } else {
        period_limit = (1ll << 16);
    }
    double k = ceil(t / period_limit);
    if (t < 1.0 || k > 65536.0) return BSP_STATUS_ERROR;
    return bsp_tim_set(device, (uint32_t)(t / k - 1.0), (uint32_t)k - 1U);
}

// 0 <= blank <= 1
// usage: bsp_tim_set_duty(&htim1, TIM_CHANNEL_1, 0.5);
bsp_status_t bsp_tim_set_duty(TIM_HandleTypeDef *device, uint32_t channel, float duty) {
    if (device == NULL || !IS_TIM_CHANNELS(channel) || !isfinite(duty) || duty < 0.0f || duty > 1.0f) {
        return BSP_STATUS_ERROR;
    }
    const uint64_t period_ticks = (uint64_t) device->Init.Period + 1ULL;
    const double scaled = (double) period_ticks * (double) duty;
    uint32_t compare;
    if (scaled >= (double) UINT32_MAX) {
        compare = UINT32_MAX;
    } else if (scaled <= 0.0) {
        compare = 0U;
    } else {
        compare = (uint32_t) scaled;
    }
    __HAL_TIM_SET_COMPARE(device, channel, compare);
    return BSP_STATUS_OK;
}

bsp_status_t bsp_tim_pwm_enable(TIM_HandleTypeDef *device, uint32_t channel) {
    if (device == NULL || !IS_TIM_CHANNELS(channel)) return BSP_STATUS_ERROR;
    if (TIM_CHANNEL_STATE_GET(device, channel) == HAL_TIM_CHANNEL_STATE_BUSY) {
        return BSP_STATUS_OK;
    }
    return bsp_status_from_hal(HAL_TIM_PWM_Start(device, channel));
}

bsp_status_t bsp_tim_pwm_disable(TIM_HandleTypeDef *device, uint32_t channel) {
    if (device == NULL || !IS_TIM_CHANNELS(channel)) return BSP_STATUS_ERROR;
    return bsp_status_from_hal(HAL_TIM_PWM_Stop(device, channel));
}

bsp_status_t bsp_tim_set_callback(TIM_HandleTypeDef *device, void (*callback)(TIM_HandleTypeDef *htim)) {
    if (device == NULL || callback == NULL) return BSP_STATUS_ERROR;
    HAL_StatusTypeDef hal = HAL_TIM_Base_Stop_IT(device);
    if (hal == HAL_OK) hal = HAL_TIM_RegisterCallback(device, HAL_TIM_PERIOD_ELAPSED_CB_ID, callback);
    if (hal == HAL_OK) {
        __HAL_TIM_CLEAR_FLAG(device, TIM_FLAG_UPDATE);
        hal = HAL_TIM_Base_Start_IT(device);
    }
    return bsp_status_from_hal(hal);
}
