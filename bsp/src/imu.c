//
// Created by fish on 2025/9/26.
//

#include "bsp/imu.h"

#include <string.h>

#include "bsp/spi.h"
#include "bsp/time.h"
#include "bsp/bmi088_reg.h"

#include "gpio.h"

#define SPI_PORT hspi2

#define ACCEL_CS_LOW()                                                      \
    HAL_GPIO_WritePin(ACC_CS_GPIO_Port, ACC_CS_Pin, GPIO_PIN_RESET)
#define ACCEL_CS_HIGH()                                                     \
    HAL_GPIO_WritePin(ACC_CS_GPIO_Port, ACC_CS_Pin, GPIO_PIN_SET)

#define GYRO_CS_LOW()                                                       \
    HAL_GPIO_WritePin(GYRO_CS_GPIO_Port, GYRO_CS_Pin, GPIO_PIN_RESET)
#define GYRO_CS_HIGH()                                                      \
    HAL_GPIO_WritePin(GYRO_CS_GPIO_Port, GYRO_CS_Pin, GPIO_PIN_SET)


const float g = 9.80665f;

/**
 * @brief 将原始值转为以 m/s^2 为单位的加速度
 * @{
 */
#define BMI088_ACCEL_3G_SEN  (g * 3.f / 32768)
#define BMI088_ACCEL_6G_SEN  (g * 6.f / 32768)
#define BMI088_ACCEL_12G_SEN (g * 12.f / 32768)
#define BMI088_ACCEL_24G_SEN (g * 24.f / 32768)
/** @} */

/**
 * @brief 将原始值转为以 rad/s 为单位的角速度
 * @{
 */
#define BMI088_GYRO_2000_SEN ((float) M_PI / 180.f * 2000.f / 32768)
#define BMI088_GYRO_1000_SEN ((float) M_PI / 180.f * 1000.f / 32768)
#define BMI088_GYRO_500_SEN  ((float) M_PI / 180.f * 500.f / 32768)
#define BMI088_GYRO_250_SEN  ((float) M_PI / 180.f * 250.f / 32768)
#define BMI088_GYRO_125_SEN  ((float) M_PI / 180.f * 125.f / 32768)
/** @} */

#define BMI088_TEMP_FACTOR 0.125f
#define BMI088_TEMP_OFFSET 23.0f
#define BMI088_TEMP_READ_DIV 100U

static uint8_t tx_buf[10];
static uint8_t rx_buf[10];
static float cached_temp = BMI088_TEMP_OFFSET;
static uint32_t temp_read_counter = 0;

static int16_t read_le16(const uint8_t *buf) {
    return (int16_t) ((uint16_t) buf[0] | ((uint16_t) buf[1] << 8));
}

static bsp_status_t write_reg(uint8_t addr, uint8_t val) {
    const uint8_t buf[2] = { addr & 0x7f, val };
    return bsp_spi_send(&SPI_PORT, buf, 2);
}

static bsp_status_t read_reg(uint8_t addr, size_t len) {
    const size_t frame_len = len + 1;
    if (frame_len > sizeof tx_buf) return BSP_STATUS_ERROR;

    tx_buf[0] = addr | 0x80;
    return bsp_spi_send_recv(&SPI_PORT, tx_buf, rx_buf, (uint16_t) frame_len);
}

static bsp_status_t accel_write(uint8_t addr, uint8_t val, uint32_t idle_us) {
    ACCEL_CS_LOW();
    const bsp_status_t status = write_reg(addr, val);
    ACCEL_CS_HIGH();
    /* BMI088 requires post-CS-high write idle time (>=2 us normal, >=1000 us suspend). */
    if (idle_us > 0U) bsp_time_delay_us(idle_us);
    return status;
}

static bsp_status_t gyro_write(uint8_t addr, uint8_t val, uint32_t idle_us) {
    GYRO_CS_LOW();
    const bsp_status_t status = write_reg(addr, val);
    GYRO_CS_HIGH();
    if (idle_us > 0U) bsp_time_delay_us(idle_us);
    return status;
}

static bsp_status_t accel_read(uint8_t addr, uint8_t *buf, uint8_t len) {
    ACCEL_CS_LOW();
    const bsp_status_t status = read_reg(addr, len + 1);
    if (status == BSP_STATUS_OK) memcpy(buf, rx_buf + 2, len);
    ACCEL_CS_HIGH();
    return status;
}

static bsp_status_t gyro_read(uint8_t addr, uint8_t *buf, uint8_t len) {
    GYRO_CS_LOW();
    const bsp_status_t status = read_reg(addr, len);
    if (status == BSP_STATUS_OK) memcpy(buf, rx_buf + 1, len);
    GYRO_CS_HIGH();
    return status;
}

bsp_status_t bsp_imu_init(void) {
    uint8_t resp = 0;

    /* Ensure both chip selects are idle HIGH and generate a CSB1 rising edge to enter SPI mode. */
    ACCEL_CS_HIGH();
    GYRO_CS_HIGH();
    bsp_time_delay(1);
    (void) accel_read(BMI088_ACC_CHIP_ID, &resp, 1);
    bsp_time_delay_us(1000);

    bsp_status_t status = accel_write(BMI088_ACC_SOFTRESET, BMI088_ACC_SOFTRESET_VALUE, 1000);
    if (status != BSP_STATUS_OK) return status;
    bsp_time_delay(50);

    status = gyro_write(BMI088_GYRO_SOFTRESET, BMI088_GYRO_SOFTRESET_VALUE, 1000);
    if (status != BSP_STATUS_OK) return status;
    bsp_time_delay(50);

    /* Accelerometer returns to I2C mode after soft reset; first read switches back to SPI. */
    status = accel_read(BMI088_ACC_CHIP_ID, &resp, 1);
    if (status != BSP_STATUS_OK) return status;
    bsp_time_delay_us(1000);

    status = accel_read(BMI088_ACC_CHIP_ID, &resp, 1);
    if (status != BSP_STATUS_OK) return status;
    if (resp != BMI088_ACC_CHIP_ID_VALUE) return BSP_STATUS_OFFLINE;

    status = gyro_read(BMI088_GYRO_CHIP_ID, &resp, 1);
    if (status != BSP_STATUS_OK) return status;
    if (resp != BMI088_GYRO_CHIP_ID_VALUE) return BSP_STATUS_OFFLINE;

    status = accel_write(BMI088_ACC_PWR_CONF, 0x00, 1000);
    if (status != BSP_STATUS_OK) return status;
    bsp_time_delay(5);

    status = accel_write(BMI088_ACC_PWR_CTRL, 0x04, 1000);
    if (status != BSP_STATUS_OK) return status;
    bsp_time_delay(50);

    const uint8_t acc_range = BMI088_ACC_RANGE_3G;
    const uint8_t acc_conf = BMI088_ACC_NORMAL | BMI088_ACC_800_HZ | BMI088_ACC_CONF_MUST_Set;
    const uint8_t gyro_range = BMI088_GYRO_2000;
    const uint8_t gyro_bw = BMI088_GYRO_1000_116_HZ | BMI088_GYRO_BANDWIDTH_MUST_Set;

    status = accel_write(BMI088_ACC_RANGE, acc_range, 200);
    if (status == BSP_STATUS_OK) status = gyro_write(BMI088_GYRO_RANGE, gyro_range, 200);
    if (status == BSP_STATUS_OK) status = accel_write(BMI088_ACC_CONF, acc_conf, 200);
    if (status == BSP_STATUS_OK) status = gyro_write(BMI088_GYRO_BANDWIDTH, gyro_bw, 200);
    if (status != BSP_STATUS_OK) return status;

    if (accel_read(BMI088_ACC_RANGE, &resp, 1) != BSP_STATUS_OK || (resp & 0x03U) != acc_range) {
        return BSP_STATUS_ERROR;
    }
    if (accel_read(BMI088_ACC_CONF, &resp, 1) != BSP_STATUS_OK || resp != acc_conf) {
        return BSP_STATUS_ERROR;
    }
    if (gyro_read(BMI088_GYRO_RANGE, &resp, 1) != BSP_STATUS_OK || resp != gyro_range) {
        return BSP_STATUS_ERROR;
    }
    if (gyro_read(BMI088_GYRO_BANDWIDTH, &resp, 1) != BSP_STATUS_OK || (resp & 0x0FU) != (gyro_bw & 0x0FU)) {
        return BSP_STATUS_ERROR;
    }

    temp_read_counter = 0;
    return BSP_STATUS_OK;
}

bsp_status_t bsp_imu_read(bsp_imu_data_t *data) {
    if (data == NULL) return BSP_STATUS_ERROR;
    bsp_imu_data_t ret = { 0 };
    uint8_t buf[6];

    bsp_status_t status = accel_read(BMI088_ACCEL_XOUT_L, buf, 6);
    if (status != BSP_STATUS_OK) return status;
    for (uint8_t i = 0; i < 3; i++) {
        ret.accel[i] = (float) read_le16(&buf[i * 2U]) * BMI088_ACCEL_3G_SEN;
    }

    status = gyro_read(BMI088_GYRO_X_L, buf, 6);
    if (status != BSP_STATUS_OK) return status;
    for (uint8_t i = 0; i < 3; i++) {
        ret.gyro[i] = (float) read_le16(&buf[i * 2U]) * BMI088_GYRO_2000_SEN;
    }

    /* BMI088 temperature updates every 1.28 s; decimate reads to ~10 Hz at 1 kHz polling. */
    if (temp_read_counter == 0U) {
        status = accel_read(BMI088_TEMP_M, buf, 2);
        if (status != BSP_STATUS_OK) return status;
        int16_t raw_temp = (int16_t) (((uint16_t) buf[0] << 3) | ((uint16_t) buf[1] >> 5));
        if (raw_temp > 1023) raw_temp -= 2048;
        cached_temp = (float) raw_temp * BMI088_TEMP_FACTOR + BMI088_TEMP_OFFSET;
    }
    if (++temp_read_counter >= BMI088_TEMP_READ_DIV) {
        temp_read_counter = 0;
    }
    ret.temp = cached_temp;

    *data = ret;
    return BSP_STATUS_OK;
}
