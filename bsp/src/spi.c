//
// Created by fish on 2025/9/25.
//

#include "bsp/spi.h"

#define BSP_SPI_TIMEOUT_MS 5U

static bsp_status_t spi_finish(SPI_HandleTypeDef *device, HAL_StatusTypeDef hal) {
    if (hal != HAL_OK) {
        (void) HAL_SPI_Abort(device);
    }
    return bsp_status_from_hal(hal);
}

bsp_status_t bsp_spi_send(SPI_HandleTypeDef *device, const uint8_t *data, uint16_t len) {
    if (device == NULL || data == NULL || len == 0) return BSP_STATUS_ERROR;
    return spi_finish(device, HAL_SPI_Transmit(device, data, len, BSP_SPI_TIMEOUT_MS));
}

bsp_status_t bsp_spi_recv(SPI_HandleTypeDef *device, uint8_t *data, uint16_t len) {
    if (device == NULL || data == NULL || len == 0) return BSP_STATUS_ERROR;
    return spi_finish(device, HAL_SPI_Receive(device, data, len, BSP_SPI_TIMEOUT_MS));
}

bsp_status_t bsp_spi_send_recv(SPI_HandleTypeDef *device, const uint8_t *data, uint8_t *recv, uint16_t len) {
    if (device == NULL || data == NULL || recv == NULL || len == 0) return BSP_STATUS_ERROR;
    return spi_finish(device, HAL_SPI_TransmitReceive(device, data, recv, len, BSP_SPI_TIMEOUT_MS));
}
