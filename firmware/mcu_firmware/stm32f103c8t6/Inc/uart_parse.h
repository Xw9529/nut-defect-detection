#ifndef UART_PARSE_H
#define UART_PARSE_H

#include "stm32f10x.h"   /* StdPeriph: USART_TypeDef + 全部 stdint 类型 */
#define RX_BUF_SIZE 256

/* [优化] USART1_TX DMA发送开关: 注释此行即回退到阻塞发送 */
#define USE_UART_DMA

/* ISR与主循环共享变量加volatile */
extern volatile uint8_t  rx_buf[RX_BUF_SIZE];
extern volatile uint32_t g_cs_fail_count;
extern volatile uint8_t  g_cmd_line_ready;

/* 【H-03修复】USART硬件错误标志(ISR置位, 主循环消费) */
extern volatile uint8_t  g_uart_error_flag;

/* 【L-02修复】行缓冲区溢出标志(ISR置位, 主循环可查询) */
extern volatile uint8_t  g_line_overflow_flag;

/* [急停协议] 急停状态标志: 0=正常, 1=急停触发 */
extern volatile uint8_t  g_emergency_stop_active;

/* [优化] DMA发送忙标志: ISR(CpltCallback)清零, 主循环检查/等待 */
#ifdef USE_UART_DMA
extern volatile uint8_t  g_dma_tx_busy;
#endif

/* StdPeriph USART1中断处理: rx_buf 填充 + IDLE 帧完成检测 (供 stm32f1xx_it.c 中 USART1_IRQHandler 调用) */
void UART1_IRQ_Handler(void);

/* 主循环调用: 消费完整命令行(校验+解析+发送) */
void UART_ProcessLine(void);

/* 主循环调用: 工件到位主动上报 */
void UART_WorkpieceCheck(void);

/* 内部: 解析单条命令 */
void ParseCommand(const char *line);

/* 重新启动 UART RX 中断接收 (错误恢复后调用) */
void UART_StartRxIT(void);

/* 【Fix HB-01】心跳上报: 供 main.c 主循环定时调用, 1秒间隔 */
void UART_SendHeartbeat(void);

/* [CRITICAL-8 Fix] 接收超时检查: 主循环每100ms调用, 200ms超时清空缓冲区 */
void UART_CheckRxTimeout(void);

#endif
