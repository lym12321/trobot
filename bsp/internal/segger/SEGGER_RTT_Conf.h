#ifndef SEGGER_RTT_CONF_H
#define SEGGER_RTT_CONF_H

#define RTT_USE_ASM 0
#define RTT__DMB() __asm volatile("dmb" ::: "memory")
#define SEGGER_RTT_SECTION ".dma_buffer"
#define SEGGER_RTT_MAX_NUM_UP_BUFFERS (2)
#define SEGGER_RTT_MAX_INTERRUPT_PRIORITY (0x50u)

#endif
