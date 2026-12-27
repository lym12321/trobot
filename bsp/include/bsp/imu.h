//
// Created by fish on 2025/9/26.
//

#pragma once

#include "bsp/def.h"

typedef struct {
    float accel[3];  // m/s^2, sensor axes
    float gyro[3];   // rad/s, sensor axes
    float temp;      // deg C
} bsp_imu_data_t;

typedef struct {
    uint32_t sequence;
    uint32_t timestamp_ms;
    uint32_t gyro_cycles;
    uint32_t accel_cycles;
    uint32_t accel_sequence;
} bsp_imu_sample_t;

#ifdef __cplusplus
extern "C" {
#endif

/**
 * 初始化板载 bmi088
 */
bsp_status_t bsp_imu_init(void);

/** 在 bsp_dwt_init() 后由唯一采样任务启用 DRDY 和 SPI2 DMA，独占该任务的默认通知槽。 */
bsp_status_t bsp_imu_start(void);

/** 仅采样任务调用。等待 DMA 完成的最新陀螺仪帧，事件可合并。时间为 DRDY 时的毫秒和 DWT 周期。
 * 加速度帧可复用，检查 accel_sequence 判断更新。仅成功时写入输出。
 * timeout_ms 限制通知等待时间，传输故障时由本任务额外执行 SPI2 和 DMA 恢复。
 */
bsp_status_t bsp_imu_wait(bsp_imu_data_t *data, bsp_imu_sample_t *sample, uint32_t timeout_ms);

/**
 * 启用 DRDY 前同步读取 bmi088 数据
 * @param data 输出数据；加速度单位为 m/s^2，陀螺仪单位为 rad/s，温度单位为 deg C
 */
bsp_status_t bsp_imu_read(bsp_imu_data_t *data);

#ifdef __cplusplus
}
#endif
