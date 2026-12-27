#include "w25q64.h"

#include <stdbool.h>

#include "bsp/sys.h"
#include "bsp/time.h"

extern OSPI_HandleTypeDef hospi2;

#define W25Q_IO_TIMEOUT_MS 20U

static void ospi_recover(void)
{
    /* HAL_OSPI_Abort skips the ERROR state set by a polling timeout. */
    if (__HAL_OSPI_GET_FLAG(&hospi2, HAL_OSPI_FLAG_BUSY))
    {
        __DSB();
        SET_BIT(hospi2.Instance->CR, OCTOSPI_CR_ABORT);
        const uint32_t start = HAL_GetTick();
        while (__HAL_OSPI_GET_FLAG(&hospi2, HAL_OSPI_FLAG_BUSY) &&
               HAL_GetTick() - start < W25Q_IO_TIMEOUT_MS)
        {
        }
    }
    if (!__HAL_OSPI_GET_FLAG(&hospi2, HAL_OSPI_FLAG_BUSY) && (hospi2.Instance->CR & OCTOSPI_CR_EN))
    {
        __HAL_OSPI_CLEAR_FLAG(&hospi2, HAL_OSPI_FLAG_TC | HAL_OSPI_FLAG_SM | HAL_OSPI_FLAG_TE | HAL_OSPI_FLAG_TO);
        hospi2.State = HAL_OSPI_STATE_READY;
        return;
    }

    __HAL_RCC_OSPI2_FORCE_RESET();
    __HAL_RCC_OSPI2_RELEASE_RESET();
    /* HAL_OSPI_Init restores a 5 s timeout. Only enter it with the reset peripheral idle. */
    if (__HAL_OSPI_GET_FLAG(&hospi2, HAL_OSPI_FLAG_BUSY))
    {
        hospi2.State = HAL_OSPI_STATE_ERROR;
        return;
    }

    __HAL_OSPI_RESET_HANDLE_STATE(&hospi2);
    if (HAL_OSPI_Init(&hospi2) != HAL_OK)
    {
        hospi2.State = HAL_OSPI_STATE_ERROR;
    }
}

static bool ospi_wait_flag(uint32_t flag, FlagStatus state, uint32_t start)
{
    while (__HAL_OSPI_GET_FLAG(&hospi2, flag) != state)
    {
        /* A preemption between the status and tick reads can outlast the timeout. */
        if (HAL_GetTick() - start > W25Q_IO_TIMEOUT_MS)
        {
            return __HAL_OSPI_GET_FLAG(&hospi2, flag) == state &&
                   !__HAL_OSPI_GET_FLAG(&hospi2, HAL_OSPI_FLAG_TE);
        }
    }
    return true;
}

static bool ospi_command(OSPI_RegularCmdTypeDef *cmd)
{
    const uint32_t start = HAL_GetTick();
    if (hospi2.State != HAL_OSPI_STATE_READY || !ospi_wait_flag(HAL_OSPI_FLAG_BUSY, RESET, start))
    {
        return false;
    }

    __HAL_OSPI_CLEAR_FLAG(&hospi2, HAL_OSPI_FLAG_TC | HAL_OSPI_FLAG_TE | HAL_OSPI_FLAG_SM);
    if (cmd->DataMode != HAL_OSPI_DATA_NONE)
    {
        return HAL_OSPI_Command(&hospi2, cmd, W25Q_IO_TIMEOUT_MS) == HAL_OK;
    }

    /* HAL_OSPI_Command clears TC even on timeout. Issue the W25Q64 instruction only once. */
    hospi2.ErrorCode = HAL_OSPI_ERROR_NONE;
    OCTOSPI_TypeDef *ospi = hospi2.Instance;
    CLEAR_BIT(ospi->CR, OCTOSPI_CR_FMODE);
    CLEAR_BIT(ospi->TCR, OCTOSPI_TCR_DCYC);
    ospi->CCR = cmd->InstructionMode | cmd->AddressMode | cmd->AddressSize;
    ospi->IR = cmd->Instruction;
    if (cmd->AddressMode != HAL_OSPI_ADDRESS_NONE)
    {
        ospi->AR = cmd->Address;
    }
    if (!ospi_wait_flag(HAL_OSPI_FLAG_TC, SET, start))
    {
        return false;
    }
    __HAL_OSPI_CLEAR_FLAG(&hospi2, HAL_OSPI_FLAG_TC);
    return true;
}

static bool ospi_transfer(OSPI_RegularCmdTypeDef *cmd, uint8_t *buf, bool read)
{
    if (!ospi_command(cmd))
    {
        return false;
    }

    const HAL_StatusTypeDef status = read ? HAL_OSPI_Receive(&hospi2, buf, W25Q_IO_TIMEOUT_MS)
                                          : HAL_OSPI_Transmit(&hospi2, buf, W25Q_IO_TIMEOUT_MS);
    if (status == HAL_OK)
    {
        return true;
    }
    if (hospi2.ErrorCode != HAL_OSPI_ERROR_TIMEOUT || __HAL_OSPI_GET_FLAG(&hospi2, HAL_OSPI_FLAG_TE))
    {
        return false;
    }

    /* Resume at HAL's cursor only if the original wait has completed. */
    const uint32_t flags = read ? HAL_OSPI_FLAG_FT | HAL_OSPI_FLAG_TC : HAL_OSPI_FLAG_FT;
    if (!__HAL_OSPI_GET_FLAG(&hospi2, hospi2.XferCount ? flags : HAL_OSPI_FLAG_TC))
    {
        return false;
    }

    /* Bound all remaining FIFO waits together, including the final TC. */
    const uint32_t start = HAL_GetTick();
    while (hospi2.XferCount != 0U)
    {
        if (!ospi_wait_flag(flags, SET, start))
        {
            return false;
        }
        if (read)
        {
            *hospi2.pBuffPtr++ = *(__IO uint8_t *)&hospi2.Instance->DR;
        }
        else
        {
            *(__IO uint8_t *)&hospi2.Instance->DR = *hospi2.pBuffPtr++;
        }
        --hospi2.XferCount;
    }
    if (!ospi_wait_flag(HAL_OSPI_FLAG_TC, SET, start) || __HAL_OSPI_GET_FLAG(&hospi2, HAL_OSPI_FLAG_TE))
    {
        return false;
    }
    __HAL_OSPI_CLEAR_FLAG(&hospi2, HAL_OSPI_FLAG_TC);
    hospi2.ErrorCode = HAL_OSPI_ERROR_NONE;
    hospi2.State = HAL_OSPI_STATE_READY;
    return true;
}

static bool ospi_poll(const OSPI_AutoPollingTypeDef *cfg, uint32_t timeout_ms)
{
    if (HAL_OSPI_AutoPolling(&hospi2, cfg, timeout_ms) == HAL_OK)
    {
        return true;
    }
    if (hospi2.ErrorCode != HAL_OSPI_ERROR_TIMEOUT || !__HAL_OSPI_GET_FLAG(&hospi2, HAL_OSPI_FLAG_SM) ||
        __HAL_OSPI_GET_FLAG(&hospi2, HAL_OSPI_FLAG_TE))
    {
        return false;
    }
    __HAL_OSPI_CLEAR_FLAG(&hospi2, HAL_OSPI_FLAG_SM);
    hospi2.ErrorCode = HAL_OSPI_ERROR_NONE;
    hospi2.State = HAL_OSPI_STATE_READY;
    return true;
}

static int8_t ospi_read_status_reg(uint8_t cmd, uint8_t *value)
{
    OSPI_RegularCmdTypeDef sCommand = {0};

    sCommand.OperationType = HAL_OSPI_OPTYPE_COMMON_CFG;
    sCommand.FlashId = HAL_OSPI_FLASH_ID_1;
    sCommand.Instruction = cmd;
    sCommand.InstructionMode = HAL_OSPI_INSTRUCTION_1_LINE;
    sCommand.InstructionSize = HAL_OSPI_INSTRUCTION_8_BITS;
    sCommand.InstructionDtrMode = HAL_OSPI_INSTRUCTION_DTR_DISABLE;
    sCommand.AddressMode = HAL_OSPI_ADDRESS_NONE;
    sCommand.AlternateBytesMode = HAL_OSPI_ALTERNATE_BYTES_NONE;
    sCommand.DataMode = HAL_OSPI_DATA_1_LINE;
    sCommand.DataDtrMode = HAL_OSPI_DATA_DTR_DISABLE;
    sCommand.NbData = 1;
    sCommand.DummyCycles = 0;
    sCommand.DQSMode = HAL_OSPI_DQS_DISABLE;
    sCommand.SIOOMode = HAL_OSPI_SIOO_INST_EVERY_CMD;

    if (!ospi_transfer(&sCommand, value, true))
    {
        ospi_recover();
        return W25Qxx_ERROR_AUTOPOLLING;
    }
    return OSPI_W25Qxx_OK;
}

static int8_t ospi_wait_ready(uint32_t timeout_ms, bool yield_wait)
{
    if (yield_wait && !bsp_sys_in_isr())
    {
        const uint32_t start = bsp_time_get_ms();
        for (;;)
        {
            uint8_t sr1 = 0;
            if (ospi_read_status_reg(W25Qxx_CMD_ReadStatus_REG1, &sr1) != OSPI_W25Qxx_OK)
            {
                return W25Qxx_ERROR_AUTOPOLLING;
            }
            if ((sr1 & W25Qxx_Status_REG1_BUSY) == 0U)
            {
                return OSPI_W25Qxx_OK;
            }
            if (bsp_time_get_ms() - start >= timeout_ms)
            {
                return W25Qxx_ERROR_AUTOPOLLING;
            }
            bsp_time_delay(1);
        }
    }

    OSPI_RegularCmdTypeDef sCommand = {0};
    OSPI_AutoPollingTypeDef sConfig = {0};

    sCommand.OperationType = HAL_OSPI_OPTYPE_COMMON_CFG;
    sCommand.FlashId = HAL_OSPI_FLASH_ID_1;
    sCommand.Instruction = W25Qxx_CMD_ReadStatus_REG1;
    sCommand.InstructionMode = HAL_OSPI_INSTRUCTION_1_LINE;
    sCommand.InstructionSize = HAL_OSPI_INSTRUCTION_8_BITS;
    sCommand.InstructionDtrMode = HAL_OSPI_INSTRUCTION_DTR_DISABLE;
    sCommand.AddressMode = HAL_OSPI_ADDRESS_NONE;
    sCommand.AlternateBytesMode = HAL_OSPI_ALTERNATE_BYTES_NONE;
    sCommand.DataMode = HAL_OSPI_DATA_1_LINE;
    sCommand.DataDtrMode = HAL_OSPI_DATA_DTR_DISABLE;
    sCommand.NbData = 1;
    sCommand.DummyCycles = 0;
    sCommand.DQSMode = HAL_OSPI_DQS_DISABLE;
    sCommand.SIOOMode = HAL_OSPI_SIOO_INST_EVERY_CMD;

    if (!ospi_command(&sCommand))
    {
        ospi_recover();
        return W25Qxx_ERROR_AUTOPOLLING;
    }

    sConfig.Match = 0;
    sConfig.MatchMode = HAL_OSPI_MATCH_MODE_AND;
    sConfig.Interval = 0x10;
    sConfig.AutomaticStop = HAL_OSPI_AUTOMATIC_STOP_ENABLE;
    sConfig.Mask = W25Qxx_Status_REG1_BUSY;

    if (!ospi_poll(&sConfig, timeout_ms))
    {
        ospi_recover();
        return W25Qxx_ERROR_AUTOPOLLING;
    }
    return OSPI_W25Qxx_OK;
}

static int8_t ospi_reset_device(void)
{
    OSPI_RegularCmdTypeDef sCommand = {0};

    /* Release Continuous Read Mode (M[5:4] = 11b) in case the Flash stayed in CRM across MCU reset. */
    sCommand.OperationType = HAL_OSPI_OPTYPE_COMMON_CFG;
    sCommand.FlashId = HAL_OSPI_FLASH_ID_1;
    sCommand.Instruction = 0xFF;
    sCommand.InstructionMode = HAL_OSPI_INSTRUCTION_4_LINES;
    sCommand.InstructionSize = HAL_OSPI_INSTRUCTION_8_BITS;
    sCommand.InstructionDtrMode = HAL_OSPI_INSTRUCTION_DTR_DISABLE;
    sCommand.AddressMode = HAL_OSPI_ADDRESS_NONE;
    sCommand.AlternateBytesMode = HAL_OSPI_ALTERNATE_BYTES_NONE;
    sCommand.DataMode = HAL_OSPI_DATA_NONE;
    sCommand.DataDtrMode = HAL_OSPI_DATA_DTR_DISABLE;
    sCommand.DummyCycles = 0;
    sCommand.DQSMode = HAL_OSPI_DQS_DISABLE;
    sCommand.SIOOMode = HAL_OSPI_SIOO_INST_EVERY_CMD;

    if (!ospi_command(&sCommand))
    {
        ospi_recover();
        return W25Qxx_ERROR_INIT;
    }

    sCommand.InstructionMode = HAL_OSPI_INSTRUCTION_1_LINE;
    sCommand.Instruction = W25Qxx_CMD_EnableReset;
    if (!ospi_command(&sCommand))
    {
        ospi_recover();
        return W25Qxx_ERROR_INIT;
    }

    sCommand.Instruction = W25Qxx_CMD_ResetDevice;
    if (!ospi_command(&sCommand))
    {
        ospi_recover();
        return W25Qxx_ERROR_INIT;
    }

    /* W25Q64JV tRST max is 30 us. */
    bsp_time_delay_us(50);
    return OSPI_W25Qxx_OK;
}

int8_t OSPI_W25Qxx_WriteEnable(void)
{
    OSPI_RegularCmdTypeDef sCommand = {0};
    OSPI_AutoPollingTypeDef sConfig = {0};

    sCommand.OperationType = HAL_OSPI_OPTYPE_COMMON_CFG;
    sCommand.FlashId = HAL_OSPI_FLASH_ID_1;
    sCommand.Instruction = W25Qxx_CMD_WriteEnable;
    sCommand.InstructionMode = HAL_OSPI_INSTRUCTION_1_LINE;
    sCommand.InstructionSize = HAL_OSPI_INSTRUCTION_8_BITS;
    sCommand.InstructionDtrMode = HAL_OSPI_INSTRUCTION_DTR_DISABLE;
    sCommand.AddressMode = HAL_OSPI_ADDRESS_NONE;
    sCommand.AlternateBytesMode = HAL_OSPI_ALTERNATE_BYTES_NONE;
    sCommand.DataMode = HAL_OSPI_DATA_NONE;
    sCommand.DataDtrMode = HAL_OSPI_DATA_DTR_DISABLE;
    sCommand.DummyCycles = 0;
    sCommand.DQSMode = HAL_OSPI_DQS_DISABLE;
    sCommand.SIOOMode = HAL_OSPI_SIOO_INST_EVERY_CMD;

    if (!ospi_command(&sCommand))
    {
        ospi_recover();
        return W25Qxx_ERROR_WriteEnable;
    }

    sCommand.Instruction = W25Qxx_CMD_ReadStatus_REG1;
    sCommand.DataMode = HAL_OSPI_DATA_1_LINE;
    sCommand.NbData = 1;

    if (!ospi_command(&sCommand))
    {
        ospi_recover();
        return W25Qxx_ERROR_WriteEnable;
    }

    sConfig.Match = W25Qxx_Status_REG1_WEL;
    sConfig.MatchMode = HAL_OSPI_MATCH_MODE_AND;
    sConfig.Interval = 0x10;
    sConfig.AutomaticStop = HAL_OSPI_AUTOMATIC_STOP_ENABLE;
    sConfig.Mask = W25Qxx_Status_REG1_WEL;

    if (!ospi_poll(&sConfig, W25Q_IO_TIMEOUT_MS))
    {
        ospi_recover();
        return W25Qxx_ERROR_AUTOPOLLING;
    }
    return OSPI_W25Qxx_OK;
}

static int8_t ospi_ensure_quad_enable(void)
{
    uint8_t sr2 = 0;
    if (ospi_read_status_reg(W25Qxx_CMD_ReadStatus_REG2, &sr2) != OSPI_W25Qxx_OK)
    {
        return W25Qxx_ERROR_INIT;
    }
    if ((sr2 & W25Qxx_Status_REG2_QE) != 0U)
    {
        return OSPI_W25Qxx_OK;
    }

    if (OSPI_W25Qxx_WriteEnable() != OSPI_W25Qxx_OK)
    {
        return W25Qxx_ERROR_INIT;
    }

    OSPI_RegularCmdTypeDef sCommand = {0};
    sCommand.OperationType = HAL_OSPI_OPTYPE_COMMON_CFG;
    sCommand.FlashId = HAL_OSPI_FLASH_ID_1;
    sCommand.Instruction = W25Qxx_CMD_WriteStatus_REG2;
    sCommand.InstructionMode = HAL_OSPI_INSTRUCTION_1_LINE;
    sCommand.InstructionSize = HAL_OSPI_INSTRUCTION_8_BITS;
    sCommand.InstructionDtrMode = HAL_OSPI_INSTRUCTION_DTR_DISABLE;
    sCommand.AddressMode = HAL_OSPI_ADDRESS_NONE;
    sCommand.AlternateBytesMode = HAL_OSPI_ALTERNATE_BYTES_NONE;
    sCommand.DataMode = HAL_OSPI_DATA_1_LINE;
    sCommand.DataDtrMode = HAL_OSPI_DATA_DTR_DISABLE;
    sCommand.NbData = 1;
    sCommand.DummyCycles = 0;
    sCommand.DQSMode = HAL_OSPI_DQS_DISABLE;
    sCommand.SIOOMode = HAL_OSPI_SIOO_INST_EVERY_CMD;

    sr2 |= W25Qxx_Status_REG2_QE;
    if (!ospi_transfer(&sCommand, &sr2, false))
    {
        ospi_recover();
        return W25Qxx_ERROR_INIT;
    }
    if (ospi_wait_ready(50U, true) != OSPI_W25Qxx_OK)
    {
        return W25Qxx_ERROR_INIT;
    }
    if (ospi_read_status_reg(W25Qxx_CMD_ReadStatus_REG2, &sr2) != OSPI_W25Qxx_OK ||
        (sr2 & W25Qxx_Status_REG2_QE) == 0U)
    {
        return W25Qxx_ERROR_INIT;
    }
    return OSPI_W25Qxx_OK;
}

int8_t OSPI_W25Qxx_Init(void)
{
    if (ospi_reset_device() != OSPI_W25Qxx_OK)
    {
        return W25Qxx_ERROR_INIT;
    }

    const uint32_t device_id = OSPI_W25Qxx_ReadID();
    if (device_id != W25Qxx_FLASH_ID)
    {
        return W25Qxx_ERROR_INIT;
    }

    return ospi_ensure_quad_enable();
}

uint32_t OSPI_W25Qxx_ReadID(void)
{
    OSPI_RegularCmdTypeDef sCommand = {0};
    uint8_t rx_buf[3] = {0};

    sCommand.OperationType = HAL_OSPI_OPTYPE_COMMON_CFG;
    sCommand.FlashId = HAL_OSPI_FLASH_ID_1;
    sCommand.Instruction = W25Qxx_CMD_JedecID;
    sCommand.InstructionMode = HAL_OSPI_INSTRUCTION_1_LINE;
    sCommand.InstructionSize = HAL_OSPI_INSTRUCTION_8_BITS;
    sCommand.InstructionDtrMode = HAL_OSPI_INSTRUCTION_DTR_DISABLE;
    sCommand.AddressMode = HAL_OSPI_ADDRESS_NONE;
    sCommand.AlternateBytesMode = HAL_OSPI_ALTERNATE_BYTES_NONE;
    sCommand.DataMode = HAL_OSPI_DATA_1_LINE;
    sCommand.DataDtrMode = HAL_OSPI_DATA_DTR_DISABLE;
    sCommand.NbData = sizeof(rx_buf);
    sCommand.DummyCycles = 0;
    sCommand.DQSMode = HAL_OSPI_DQS_DISABLE;
    sCommand.SIOOMode = HAL_OSPI_SIOO_INST_EVERY_CMD;

    if (!ospi_transfer(&sCommand, rx_buf, true))
    {
        ospi_recover();
        return 0;
    }

    return ((uint32_t) rx_buf[0] << 16) | ((uint32_t) rx_buf[1] << 8) | rx_buf[2];
}

int8_t OSPI_W25Qxx_MemoryMappedMode(void)
{
    OSPI_RegularCmdTypeDef sCommand = {0};
    OSPI_MemoryMappedTypeDef sMemMappedCfg = {0};

    sCommand.OperationType = HAL_OSPI_OPTYPE_COMMON_CFG;
    sCommand.FlashId = HAL_OSPI_FLASH_ID_1;
    sCommand.Instruction = W25Qxx_CMD_FastReadQuad_Output;
    sCommand.InstructionMode = HAL_OSPI_INSTRUCTION_1_LINE;
    sCommand.InstructionSize = HAL_OSPI_INSTRUCTION_8_BITS;
    sCommand.InstructionDtrMode = HAL_OSPI_INSTRUCTION_DTR_DISABLE;
    sCommand.AddressMode = HAL_OSPI_ADDRESS_1_LINE;
    sCommand.AddressSize = HAL_OSPI_ADDRESS_24_BITS;
    sCommand.AddressDtrMode = HAL_OSPI_ADDRESS_DTR_DISABLE;
    sCommand.AlternateBytesMode = HAL_OSPI_ALTERNATE_BYTES_NONE;
    sCommand.AlternateBytesDtrMode = HAL_OSPI_ALTERNATE_BYTES_DTR_DISABLE;
    sCommand.DataMode = HAL_OSPI_DATA_4_LINES;
    sCommand.DataDtrMode = HAL_OSPI_DATA_DTR_DISABLE;
    sCommand.NbData = 1;
    sCommand.DummyCycles = 8;
    sCommand.DQSMode = HAL_OSPI_DQS_DISABLE;
    sCommand.SIOOMode = HAL_OSPI_SIOO_INST_EVERY_CMD;

    if (!ospi_command(&sCommand))
    {
        ospi_recover();
        return W25Qxx_ERROR_TRANSMIT;
    }

    sMemMappedCfg.TimeOutActivation = HAL_OSPI_TIMEOUT_COUNTER_DISABLE;
    sMemMappedCfg.TimeOutPeriod = 0;

    if (HAL_OSPI_MemoryMapped(&hospi2, &sMemMappedCfg) != HAL_OK)
    {
        ospi_recover();
        return W25Qxx_ERROR_MemoryMapped;
    }
    return OSPI_W25Qxx_OK;
}

static int8_t ospi_erase_region(uint8_t cmd, uint32_t addr, uint32_t align, uint32_t timeout_ms)
{
    if (addr >= W25Qxx_FlashSize || (addr % align) != 0U)
    {
        return W25Qxx_ERROR_Erase;
    }

    if (OSPI_W25Qxx_WriteEnable() != OSPI_W25Qxx_OK)
    {
        return W25Qxx_ERROR_WriteEnable;
    }

    OSPI_RegularCmdTypeDef sCommand = {0};
    sCommand.OperationType = HAL_OSPI_OPTYPE_COMMON_CFG;
    sCommand.FlashId = HAL_OSPI_FLASH_ID_1;
    sCommand.Instruction = cmd;
    sCommand.InstructionMode = HAL_OSPI_INSTRUCTION_1_LINE;
    sCommand.InstructionSize = HAL_OSPI_INSTRUCTION_8_BITS;
    sCommand.InstructionDtrMode = HAL_OSPI_INSTRUCTION_DTR_DISABLE;
    sCommand.Address = addr;
    sCommand.AddressMode = HAL_OSPI_ADDRESS_1_LINE;
    sCommand.AddressSize = HAL_OSPI_ADDRESS_24_BITS;
    sCommand.AddressDtrMode = HAL_OSPI_ADDRESS_DTR_DISABLE;
    sCommand.AlternateBytesMode = HAL_OSPI_ALTERNATE_BYTES_NONE;
    sCommand.DataMode = HAL_OSPI_DATA_NONE;
    sCommand.DataDtrMode = HAL_OSPI_DATA_DTR_DISABLE;
    sCommand.DummyCycles = 0;
    sCommand.DQSMode = HAL_OSPI_DQS_DISABLE;
    sCommand.SIOOMode = HAL_OSPI_SIOO_INST_EVERY_CMD;

    if (!ospi_command(&sCommand))
    {
        ospi_recover();
        return W25Qxx_ERROR_Erase;
    }
    return ospi_wait_ready(timeout_ms, true);
}

int8_t OSPI_W25Qxx_SectorErase(uint32_t SectorAddress)
{
    return ospi_erase_region(W25Qxx_CMD_SectorErase, SectorAddress, W25Qxx_SectorSize, 420U);
}

int8_t OSPI_W25Qxx_BlockErase_32K(uint32_t SectorAddress)
{
    return ospi_erase_region(W25Qxx_CMD_BlockErase_32K, SectorAddress, W25Qxx_BlockSize_32K, 1650U);
}

int8_t OSPI_W25Qxx_BlockErase_64K(uint32_t SectorAddress)
{
    /* W25Q64JV max 64 KB block erase time is 2000 ms. */
    return ospi_erase_region(W25Qxx_CMD_BlockErase_64K, SectorAddress, W25Qxx_BlockSize_64K, 2100U);
}

int8_t OSPI_W25Qxx_ChipErase(void)
{
    if (OSPI_W25Qxx_WriteEnable() != OSPI_W25Qxx_OK)
    {
        return W25Qxx_ERROR_WriteEnable;
    }

    OSPI_RegularCmdTypeDef sCommand = {0};
    sCommand.OperationType = HAL_OSPI_OPTYPE_COMMON_CFG;
    sCommand.FlashId = HAL_OSPI_FLASH_ID_1;
    sCommand.Instruction = W25Qxx_CMD_ChipErase;
    sCommand.InstructionMode = HAL_OSPI_INSTRUCTION_1_LINE;
    sCommand.InstructionSize = HAL_OSPI_INSTRUCTION_8_BITS;
    sCommand.InstructionDtrMode = HAL_OSPI_INSTRUCTION_DTR_DISABLE;
    sCommand.AddressMode = HAL_OSPI_ADDRESS_NONE;
    sCommand.AlternateBytesMode = HAL_OSPI_ALTERNATE_BYTES_NONE;
    sCommand.DataMode = HAL_OSPI_DATA_NONE;
    sCommand.DataDtrMode = HAL_OSPI_DATA_DTR_DISABLE;
    sCommand.DummyCycles = 0;
    sCommand.DQSMode = HAL_OSPI_DQS_DISABLE;
    sCommand.SIOOMode = HAL_OSPI_SIOO_INST_EVERY_CMD;

    if (!ospi_command(&sCommand))
    {
        ospi_recover();
        return W25Qxx_ERROR_Erase;
    }
    return ospi_wait_ready(W25Qxx_ChipErase_TIMEOUT_MAX, true);
}

int8_t OSPI_W25Qxx_WritePage(uint8_t *pBuffer, uint32_t WriteAddr, uint16_t NumByteToWrite)
{
    if (pBuffer == NULL || NumByteToWrite == 0U || NumByteToWrite > W25Qxx_PageSize ||
        WriteAddr >= W25Qxx_FlashSize || NumByteToWrite > W25Qxx_FlashSize - WriteAddr ||
        (WriteAddr % W25Qxx_PageSize) + NumByteToWrite > W25Qxx_PageSize)
    {
        return W25Qxx_ERROR_TRANSMIT;
    }

    if (OSPI_W25Qxx_WriteEnable() != OSPI_W25Qxx_OK)
    {
        return W25Qxx_ERROR_WriteEnable;
    }

    OSPI_RegularCmdTypeDef sCommand = {0};
    sCommand.OperationType = HAL_OSPI_OPTYPE_COMMON_CFG;
    sCommand.FlashId = HAL_OSPI_FLASH_ID_1;
    sCommand.Instruction = W25Qxx_CMD_QuadInputPageProgram;
    sCommand.InstructionMode = HAL_OSPI_INSTRUCTION_1_LINE;
    sCommand.InstructionSize = HAL_OSPI_INSTRUCTION_8_BITS;
    sCommand.InstructionDtrMode = HAL_OSPI_INSTRUCTION_DTR_DISABLE;
    sCommand.Address = WriteAddr;
    sCommand.AddressMode = HAL_OSPI_ADDRESS_1_LINE;
    sCommand.AddressSize = HAL_OSPI_ADDRESS_24_BITS;
    sCommand.AddressDtrMode = HAL_OSPI_ADDRESS_DTR_DISABLE;
    sCommand.AlternateBytesMode = HAL_OSPI_ALTERNATE_BYTES_NONE;
    sCommand.AlternateBytesDtrMode = HAL_OSPI_ALTERNATE_BYTES_DTR_DISABLE;
    sCommand.DataMode = HAL_OSPI_DATA_4_LINES;
    sCommand.DataDtrMode = HAL_OSPI_DATA_DTR_DISABLE;
    sCommand.NbData = NumByteToWrite;
    sCommand.DummyCycles = 0;
    sCommand.DQSMode = HAL_OSPI_DQS_DISABLE;
    sCommand.SIOOMode = HAL_OSPI_SIOO_INST_EVERY_CMD;

    if (!ospi_transfer(&sCommand, pBuffer, false))
    {
        ospi_recover();
        return W25Qxx_ERROR_TRANSMIT;
    }
    return ospi_wait_ready(W25Q_IO_TIMEOUT_MS, false);
}

int8_t OSPI_W25Qxx_WriteBuffer(uint8_t *pBuffer, uint32_t WriteAddr, uint32_t Size)
{
    if (pBuffer == NULL || Size == 0U || WriteAddr >= W25Qxx_FlashSize ||
        Size > W25Qxx_FlashSize - WriteAddr)
    {
        return W25Qxx_ERROR_TRANSMIT;
    }

    uint32_t current_size = W25Qxx_PageSize - (WriteAddr % W25Qxx_PageSize);
    if (current_size > Size)
    {
        current_size = Size;
    }

    uint32_t current_addr = WriteAddr;
    const uint32_t end_addr = WriteAddr + Size;
    uint8_t *write_data = pBuffer;

    do
    {
        if (OSPI_W25Qxx_WritePage(write_data, current_addr, (uint16_t) current_size) != OSPI_W25Qxx_OK)
        {
            return W25Qxx_ERROR_TRANSMIT;
        }
        current_addr += current_size;
        write_data += current_size;
        current_size = ((current_addr + W25Qxx_PageSize) > end_addr)
            ? (end_addr - current_addr) : W25Qxx_PageSize;
    }
    while (current_addr < end_addr);

    return OSPI_W25Qxx_OK;
}

int8_t OSPI_W25Qxx_ReadBuffer(uint8_t *pBuffer, uint32_t ReadAddr, uint32_t NumByteToRead)
{
    if (pBuffer == NULL || NumByteToRead == 0U || ReadAddr >= W25Qxx_FlashSize ||
        NumByteToRead > W25Qxx_FlashSize - ReadAddr)
    {
        return W25Qxx_ERROR_TRANSMIT;
    }

    /* 0x6B (1-1-4) avoids 0xEB Mode Bits / Continuous Read Mode and accepts arbitrary byte addresses. */
    OSPI_RegularCmdTypeDef sCommand = {0};
    sCommand.OperationType = HAL_OSPI_OPTYPE_COMMON_CFG;
    sCommand.FlashId = HAL_OSPI_FLASH_ID_1;
    sCommand.Instruction = W25Qxx_CMD_FastReadQuad_Output;
    sCommand.InstructionMode = HAL_OSPI_INSTRUCTION_1_LINE;
    sCommand.InstructionSize = HAL_OSPI_INSTRUCTION_8_BITS;
    sCommand.InstructionDtrMode = HAL_OSPI_INSTRUCTION_DTR_DISABLE;
    sCommand.Address = ReadAddr;
    sCommand.AddressMode = HAL_OSPI_ADDRESS_1_LINE;
    sCommand.AddressSize = HAL_OSPI_ADDRESS_24_BITS;
    sCommand.AddressDtrMode = HAL_OSPI_ADDRESS_DTR_DISABLE;
    sCommand.AlternateBytesMode = HAL_OSPI_ALTERNATE_BYTES_NONE;
    sCommand.AlternateBytesDtrMode = HAL_OSPI_ALTERNATE_BYTES_DTR_DISABLE;
    sCommand.DataMode = HAL_OSPI_DATA_4_LINES;
    sCommand.DataDtrMode = HAL_OSPI_DATA_DTR_DISABLE;
    sCommand.NbData = NumByteToRead;
    sCommand.DummyCycles = 8;
    sCommand.DQSMode = HAL_OSPI_DQS_DISABLE;
    sCommand.SIOOMode = HAL_OSPI_SIOO_INST_EVERY_CMD;

    if (!ospi_transfer(&sCommand, pBuffer, true))
    {
        ospi_recover();
        return W25Qxx_ERROR_TRANSMIT;
    }
    return OSPI_W25Qxx_OK;
}
