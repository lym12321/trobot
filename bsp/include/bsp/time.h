//
// Created by fish on 2025/9/13.
//

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * 获取当前系统时间戳 (ms)
 * @return 当前系统时间戳 (ms)
 */
uint32_t bsp_time_get_ms(void);

/**
 * ISR-safe system timestamp in milliseconds.
 */
uint32_t bsp_time_get_ms_isr(void);

/**
 * 获取当前系统时间戳 (us)。当前配置使用 32 位毫秒 tick，约 49.7 天回绕。
 * 仅补偿一个挂起的 SysTick。积压多个 tick，或 ISR 在 SysTick 进入后、
 * 内核计数前抢占时，时间可能倒退。调用此函数的 ISR 必须满足 FreeRTOS 的中断优先级限制。
 * @return 当前系统时间戳 (us)
 */
uint64_t bsp_time_get_us(void);

/**
 * 系统级阻塞 delay (ms)，内部按 FreeRTOS tick 转换，短延时向上取整
 * @param ms 延时时间 (ms)
 */
void bsp_time_delay(uint32_t ms);

/**
 * 系统级阻塞 delay (us)
 * @param us 延时时间 (us)
 */
void bsp_time_delay_us(uint32_t us);

/**
 * 启用 DWT 周期计数器并清零 (Cortex-M3/M4/M7)。
 * bsp_hw_init() 默认调用，计时期间请勿重复调用。
 */
void bsp_dwt_init(void);


/**
 * 读取 DWT 周期计数器当前值
 * @return 自上次复位以来的 CPU 周期数
 */
uint32_t bsp_dwt_get(void);

#ifdef __cplusplus
}
#endif
