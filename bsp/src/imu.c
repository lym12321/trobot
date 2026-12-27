//
// Created by fish on 2025/9/26.
//

#include "bsp/imu.h"

#include <stdbool.h>
#include <string.h>

#include "bsp/spi.h"
#include "bsp/time.h"
#include "bsp/sys.h"
#include "bsp/ram_domain.h"
#include "bsp/bmi088_reg.h"

#include "gpio.h"
#include "task.h"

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
#define SPI_TIMEOUT_MS 3U

/* SPI2 switches from synchronous access to DMA once the sampler takes ownership. */
static BSP_DMA_BUFFER uint8_t tx_buf[8];
static BSP_DMA_BUFFER uint8_t rx_buf[8];
static uint32_t temp_read_counter = 0;
static TaskHandle_t sampler;
static bsp_imu_sample_t events;
static uint32_t accel_ms, ready_accel_ms;

typedef struct {
    bsp_imu_sample_t sample;
    uint8_t gyro[6];
    uint8_t accel[6];
    uint8_t temp[2];
} raw_frame_t;

/* EXTI, SPI2 and both DMA streams share preemption priority 5. */
static enum { IDLE, GYRO, ACCEL, TEMP, FAULT } transfer;
static uint32_t started_ms;
static bool gyro_pending, accel_pending, temp_pending;
static bool have_accel, have_temp;
static raw_frame_t ready;

static void transfer_failed(void) {
    transfer = FAULT;
    GYRO_CS_HIGH();
    ACCEL_CS_HIGH();
    BaseType_t wake = pdFALSE;
    xTaskNotifyFromISR(sampler, 0, eSetValueWithOverwrite, &wake);
    portYIELD_FROM_ISR(wake);
}

static void start_pending(void) {
    uint16_t len;
    if (gyro_pending) {
        gyro_pending = false;
        transfer = GYRO;
        tx_buf[0] = BMI088_GYRO_X_L | 0x80;
        len = 7;
        GYRO_CS_LOW();
    } else if (accel_pending) {
        accel_pending = false;
        transfer = ACCEL;
        tx_buf[0] = BMI088_ACCEL_XOUT_L | 0x80;
        len = 8;
        ACCEL_CS_LOW();
    } else if (temp_pending) {
        temp_pending = false;
        transfer = TEMP;
        tx_buf[0] = BMI088_TEMP_M | 0x80;
        len = 4;
        ACCEL_CS_LOW();
    } else {
        return;
    }
    started_ms = bsp_time_get_ms_isr();
    __DMB();
    /* HAL would synchronously abort RX if the TX stream were still busy. */
    if (SPI_PORT.hdmatx->State != HAL_DMA_STATE_READY ||
        HAL_SPI_TransmitReceive_DMA(&SPI_PORT, tx_buf, rx_buf, len) != HAL_OK) {
        transfer_failed();
    }
}

void HAL_GPIO_EXTI_Callback(uint16_t pin) {
    if (sampler == NULL) return;
    const uint32_t cycles = bsp_dwt_get();
    const uint32_t now = bsp_time_get_ms_isr();
    if (pin == ACC_INT_Pin) {
        events.accel_cycles = cycles;
        accel_ms = now;
        ++events.accel_sequence;
        accel_pending = true;
    } else if (pin == GYRO_INT_Pin) {
        events.gyro_cycles = cycles;
        events.timestamp_ms = now;
        ++events.sequence;
        gyro_pending = true;
        if (temp_read_counter == 0) temp_pending = true;
        if (++temp_read_counter == BMI088_TEMP_READ_DIV) temp_read_counter = 0;
    } else {
        return;
    }
    if (transfer == IDLE) start_pending();
    else if (transfer != FAULT && now - started_ms >= SPI_TIMEOUT_MS) transfer_failed();
}

void HAL_SPI_TxRxCpltCallback(SPI_HandleTypeDef *spi) {
    if (spi != &SPI_PORT) return;
    BaseType_t wake = pdFALSE;
    /* A new edge of the same sensor invalidates the in-flight timestamp. */
    if (transfer == GYRO) {
        GYRO_CS_HIGH();
        if (!gyro_pending) {
            memcpy(ready.gyro, rx_buf + 1, sizeof ready.gyro);
            ready.sample.sequence = events.sequence;
            ready.sample.gyro_cycles = events.gyro_cycles;
            ready.sample.timestamp_ms = events.timestamp_ms;
            xTaskNotifyFromISR(sampler, events.sequence, eSetValueWithOverwrite, &wake);
        }
    } else if (transfer == ACCEL) {
        ACCEL_CS_HIGH();
        if (!accel_pending) {
            memcpy(ready.accel, rx_buf + 2, sizeof ready.accel);
            ready.sample.accel_cycles = events.accel_cycles;
            ready.sample.accel_sequence = events.accel_sequence;
            ready_accel_ms = accel_ms;
            have_accel = true;
        }
    } else if (transfer == TEMP) {
        ACCEL_CS_HIGH();
        memcpy(ready.temp, rx_buf + 2, sizeof ready.temp);
        have_temp = true;
    } else {
        return;
    }
    transfer = IDLE;
    start_pending();
    portYIELD_FROM_ISR(wake);
}

void HAL_SPI_ErrorCallback(SPI_HandleTypeDef *spi) {
    if (spi == &SPI_PORT && transfer != IDLE && transfer != FAULT) transfer_failed();
}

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
    if (sampler != NULL) return BSP_STATUS_BUSY;
    bsp_ram_domain_init();
    uint8_t resp = 0;

    /* Ensure both chip selects are idle HIGH and generate a CSB1 rising edge to enter SPI mode. */
    ACCEL_CS_HIGH();
    GYRO_CS_HIGH();
    bsp_time_delay(1);
    accel_read(BMI088_ACC_CHIP_ID, &resp, 1);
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

bsp_status_t bsp_imu_start(void) {
    if (sampler != NULL) return BSP_STATUS_BUSY;
    bsp_status_t status = accel_write(BMI088_INT1_IO_CTRL,
        BMI088_ACC_INT1_IO_ENABLE | BMI088_ACC_INT1_GPIO_HIGH, 200);
    if (status == BSP_STATUS_OK) status = gyro_write(BMI088_GYRO_INT3_INT4_IO_CONF, BMI088_GYRO_INT3_GPIO_HIGH, 200);
    if (status == BSP_STATUS_OK) status = gyro_write(BMI088_GYRO_INT3_INT4_IO_MAP, BMI088_GYRO_DRDY_IO_INT3, 200);
    if (status != BSP_STATUS_OK) return status;

    status = accel_write(BMI088_INT_MAP_DATA, BMI088_ACC_INT1_DRDY_INTERRUPT, 200);
    if (status == BSP_STATUS_OK) status = gyro_write(BMI088_GYRO_CTRL, BMI088_DRDY_ON, 200);
    if (status == BSP_STATUS_OK) {
        temp_read_counter = 0;
        const unsigned long state = bsp_sys_enter_critical();
        ready_accel_ms = bsp_time_get_ms();
        sampler = xTaskGetCurrentTaskHandle();
        bsp_sys_exit_critical(state);
    }
    return status;
}

static void decode_axes(float axes[3], const uint8_t bytes[6], float scale) {
    for (unsigned i = 0; i < 3; ++i) axes[i] = (float) read_le16(bytes + 2 * i) * scale;
}

static float decode_temp(const uint8_t bytes[2]) {
    int16_t raw = (int16_t) (((uint16_t) bytes[0] << 3) | (bytes[1] >> 5));
    if (raw > 1023) raw -= 2048;
    return (float) raw * BMI088_TEMP_FACTOR + BMI088_TEMP_OFFSET;
}

bsp_status_t bsp_imu_read(bsp_imu_data_t *data) {
    static float cached_temp;
    if (data == NULL) return BSP_STATUS_ERROR;
    if (sampler != NULL) return BSP_STATUS_BUSY;
    uint8_t accel[6], gyro[6];
    bsp_status_t status = accel_read(BMI088_ACCEL_XOUT_L, accel, sizeof accel);
    if (status != BSP_STATUS_OK) return status;
    status = gyro_read(BMI088_GYRO_X_L, gyro, sizeof gyro);
    if (status != BSP_STATUS_OK) return status;
    if (temp_read_counter == 0) {
        uint8_t temp[2];
        status = accel_read(BMI088_TEMP_M, temp, sizeof temp);
        if (status != BSP_STATUS_OK) return status;
        cached_temp = decode_temp(temp);
    }
    if (++temp_read_counter == BMI088_TEMP_READ_DIV) temp_read_counter = 0;
    decode_axes(data->accel, accel, BMI088_ACCEL_3G_SEN);
    decode_axes(data->gyro, gyro, BMI088_GYRO_2000_SEN);
    data->temp = cached_temp;
    return BSP_STATUS_OK;
}

static bsp_status_t recover_spi(void) {
    /* HAL may clear SPI DMA requests before both streams have stopped. Reset the
       peripheral and drain both IRQ sources before reusing the same buffers. */
    HAL_NVIC_DisableIRQ(SPI2_IRQn);
    HAL_NVIC_DisableIRQ(DMA1_Stream3_IRQn);
    HAL_NVIC_DisableIRQ(DMA1_Stream4_IRQn);
    GYRO_CS_HIGH();
    ACCEL_CS_HIGH();
    __HAL_RCC_SPI2_FORCE_RESET();
    __HAL_RCC_SPI2_RELEASE_RESET();
    const HAL_StatusTypeDef rx = HAL_DMA_Init(SPI_PORT.hdmarx);
    const HAL_StatusTypeDef tx = HAL_DMA_Init(SPI_PORT.hdmatx);
    if (rx != HAL_OK || tx != HAL_OK || HAL_SPI_Init(&SPI_PORT) != HAL_OK) return BSP_STATUS_ERROR;

    HAL_NVIC_ClearPendingIRQ(SPI2_IRQn);
    HAL_NVIC_ClearPendingIRQ(DMA1_Stream3_IRQn);
    HAL_NVIC_ClearPendingIRQ(DMA1_Stream4_IRQn);
    const unsigned long state = bsp_sys_enter_critical();
    HAL_NVIC_EnableIRQ(SPI2_IRQn);
    HAL_NVIC_EnableIRQ(DMA1_Stream3_IRQn);
    HAL_NVIC_EnableIRQ(DMA1_Stream4_IRQn);
    gyro_pending = accel_pending = temp_pending = false;
    have_accel = have_temp = false;
    ready_accel_ms = bsp_time_get_ms();
    temp_read_counter = 0;
    transfer = IDLE;
    bsp_sys_exit_critical(state);
    return BSP_STATUS_OK;
}

bsp_status_t bsp_imu_wait(bsp_imu_data_t *data, bsp_imu_sample_t *sample, uint32_t timeout_ms) {
    if (!data || !sample || xTaskGetCurrentTaskHandle() != sampler) return BSP_STATUS_ERROR;
    uint32_t sequence;
    const bool notified = xTaskNotifyWait(0, 0, &sequence, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
    const unsigned long state = bsp_sys_enter_critical();
    const uint32_t now = bsp_time_get_ms();
    if (transfer == FAULT || (transfer != IDLE && now - started_ms >= SPI_TIMEOUT_MS)) {
        transfer = FAULT;
        bsp_sys_exit_critical(state);
        if (recover_spi() != BSP_STATUS_OK || notified) return BSP_STATUS_ERROR;
        return BSP_STATUS_TIMEOUT;
    }
    if (!notified) {
        bsp_sys_exit_critical(state);
        return BSP_STATUS_TIMEOUT;
    }
    const raw_frame_t frame = ready;
    const bool offline = now - ready_accel_ms >= 5U;
    const bool valid = have_accel && have_temp && sequence == frame.sample.sequence &&
                       now - frame.sample.timestamp_ms < 2U;
    bsp_sys_exit_critical(state);
    if (offline) return BSP_STATUS_OFFLINE;
    if (!valid) return BSP_STATUS_BUSY;
    decode_axes(data->gyro, frame.gyro, BMI088_GYRO_2000_SEN);
    decode_axes(data->accel, frame.accel, BMI088_ACCEL_3G_SEN);
    data->temp = decode_temp(frame.temp);
    *sample = frame.sample;
    return BSP_STATUS_OK;
}
