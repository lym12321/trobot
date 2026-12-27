#pragma once

#include "bsp/serial.h"

#define BSP_UART_DEVICE_COUNT 6
#define BSP_UART_BUFFER_SIZE BSP_SERIAL_BUFFER_SIZE

#ifdef __cplusplus
extern "C" {
#endif

typedef bsp_serial_callback_t bsp_uart_callback_t;

/**
 * 串口阻塞发送
 * @param device 串口外设枚举类
 * @param data 待发送数据指针
 * @param len 待发送数据长度
 */
bsp_status_t bsp_uart_send(bsp_uart_e device, const uint8_t *data, uint32_t len);

/**
 * 串口异步发送
 * @param device 串口外设枚举类
 * @param data 待发送数据指针
 * @param len 待发送数据长度
 */
bsp_status_t bsp_uart_send_async(bsp_uart_e device, const uint8_t *data, uint32_t len);

/**
 * 串口阻塞打印 (格式化字符串和额外参数用法同标准 printf)
 * @param device 串口外设枚举类
 * @param fmt 格式化字符串
 * @param ... 额外参数
 */
bsp_status_t bsp_uart_printf(bsp_uart_e device, const char *fmt, ...);

/**
 * 串口异步打印 (格式化字符串和额外参数用法同标准 printf)
 * @param device 串口外设枚举类
 * @param fmt 格式化字符串
 * @param ... 额外参数
 */
bsp_status_t bsp_uart_printf_async(bsp_uart_e device, const char *fmt, ...);

/**
 * 在普通任务的临界区外注册接收回调。首次启动恢复定时器时可能等待命令入队。
 * 注册成功后，若中断中重挂接收失败，BSP 每 5 ms 重试，恢复期间可能丢帧。
 * @param device 串口外设枚举类
 * @param func 回调函数
 */
bsp_status_t bsp_uart_set_callback(bsp_uart_e device, bsp_uart_callback_t func);

/**
 * 尽量只在初始化时设置波特率。已注册接收回调或正在重配时返回 BUSY。
 * 重配期间同口发送和注册回调返回 BUSY。失败后若恢复原波特率，返回首次错误。
 * 若回滚也失败，本次调用及后续同口发送和注册均返回 OFFLINE，可重新设置波特率恢复。
 * @param device 串口外设枚举类
 * @param baudrate 波特率
 */
bsp_status_t bsp_uart_set_baudrate(bsp_uart_e device, uint32_t baudrate);

typedef struct {
    uint32_t tx_error_count;
    uint32_t rx_error_count;
    uint32_t tx_drop_count;
    bsp_status_t last_status;
} bsp_uart_stats_t;

bsp_uart_stats_t bsp_uart_stats(bsp_uart_e device);

#ifdef __cplusplus
}
#endif
