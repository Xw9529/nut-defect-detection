/**
  ******************************************************************************
  * @file    stm32f1xx_it.c — StdPeriph 中断服务例程
  * @brief   Cortex-M3 异常 + 外设中断 → 业务回调分发
  *          适配 STM32F10x_StdPeriph_Lib_V3.5.0
  ******************************************************************************
  */
#include "main.h"
#include "uart_parse.h"
#include "sensor.h"

/* SysTick 时基 (定义在 main.c) */
extern volatile uint32_t uwTick;

/* ---- Cortex-M3 系统异常 (防烧录锁死加固) ----
 * 【问题】原 while(1) 死循环:
 *   → IWDG 1s超时复位 → 若故障复现则无限复位循环
 *   → 调试器无法连接 ("Could not stop Cortex-M device") → 芯片变砖假象
 * 【方案】纯 volatile 延时 ~2s 给调试器连接窗口:
 *   - 若 IWDG 已运行: IWDG 约 1s 超时复位 (干净重启)
 *   - 若 IWDG 未运行: ~2s 后 NVIC_SystemReset() 软件复位
 *   - 调试器可在延时窗口内 halt CPU, 配合 DBGMCU_IWDG_STOP 冻结看门狗
 *   - 不访问任何外设寄存器 (APB1/APB2 时钟可能未开启, 防止二次 HardFault)
 *   - SCB 寄存器始终可访问, NVIC_SystemReset() 是 CMSIS 标准函数
 *   - 若延时中 IWDG 先复位, 也是干净重启 → 不会永远卡死 */
#define FAULT_DELAY_LOOPS  36000000u   /* ~2s @72MHz, volatile 空循环 */

/* 竞赛优化：故障诊断数据保存区 — 存放于SRAM末尾的noinit区域(0x20004FF0~0x20005000)
 *   复位后主循环启动时可在日志中输出此区域内容，辅助事后故障分析。
 *   Cortex-M3故障寄存器: CFSR(可配置故障状态), HFSR(硬故障状态),
 *   MMFAR(内存管理故障地址), BFAR(总线故障地址) */
/* 国赛冲刺：扩展诊断区到8字(32B)，完整保存所有故障寄存器，消除HFSR位截断。
 *   0x20004FE0~0x20004FFF: 32字节noinit诊断区(使用前8×uint32_t) */
#define FAULT_DIAG_BASE  ((volatile uint32_t*)0x20004FE0)
#define save_fault_regs() do { \
    FAULT_DIAG_BASE[0] = 0xDEADFAUL;  /* [0] Magic: 诊断数据有效标记 */ \
    FAULT_DIAG_BASE[1] = SCB->CFSR;   /* [1] 可配置故障状态寄存器(含MMFSR/BFSR/UFSR) */ \
    FAULT_DIAG_BASE[2] = SCB->HFSR;   /* [2] 硬故障状态寄存器(含FORCED/DEBUGEVT位) */ \
    FAULT_DIAG_BASE[3] = SCB->MMFAR;  /* [3] MemManage故障地址 */ \
    FAULT_DIAG_BASE[4] = SCB->BFAR;   /* [4] BusFault故障地址 */ \
    FAULT_DIAG_BASE[5] = 0;           /* [5] 保留 */ \
    FAULT_DIAG_BASE[6] = 0;           /* [6] 保留 */ \
    FAULT_DIAG_BASE[7] = 0xFA11DEAD;  /* [7] 尾部Magic: 数据完整性标记 */ \
} while(0)

void NMI_Handler(void) {
    save_fault_regs();
    for (volatile uint32_t d = 0; d < FAULT_DELAY_LOOPS; d++);
    NVIC_SystemReset();
    while(1);
}
void HardFault_Handler(void) {
    save_fault_regs();
    for (volatile uint32_t d = 0; d < FAULT_DELAY_LOOPS; d++);
    NVIC_SystemReset();
    while(1);
}
void MemManage_Handler(void) {
    save_fault_regs();
    for (volatile uint32_t d = 0; d < FAULT_DELAY_LOOPS; d++);
    NVIC_SystemReset();
    while(1);
}
void BusFault_Handler(void) {
    save_fault_regs();
    for (volatile uint32_t d = 0; d < FAULT_DELAY_LOOPS; d++);
    NVIC_SystemReset();
    while(1);
}
void UsageFault_Handler(void) {
    save_fault_regs();
    for (volatile uint32_t d = 0; d < FAULT_DELAY_LOOPS; d++);
    NVIC_SystemReset();
    while(1);
}
void SVC_Handler(void)           {}
void DebugMon_Handler(void)      {}
void PendSV_Handler(void)        {}

/* ---- SysTick: 1ms 时基 (替代 HAL_IncTick) ---- */
void SysTick_Handler(void) {
    uwTick++;
}

/* ---- USART1: 与 RK3588 通信 → uart_parse.c UART1_IRQ_Handler() ---- */
void USART1_IRQHandler(void) {
    UART1_IRQ_Handler();
}

/* ---- TIM3: TCRT5000 2ms定时采样 → sensor.c TIM3_IRQ_Callback() ---- */
void TIM3_IRQHandler(void) {
    if (TIM_GetITStatus(TIM3, TIM_IT_Update) != RESET) {
        TIM_ClearITPendingBit(TIM3, TIM_IT_Update);
        TIM3_IRQ_Callback();
    }
}

/* ---- DMA1_Channel4: USART1_TX DMA发送完成 → uart_parse.c ---- */
void DMA1_Channel4_IRQHandler(void) {
    if (DMA_GetITStatus(DMA1_IT_TC4) != RESET) {
        DMA_ClearITPendingBit(DMA1_IT_TC4);
        /* DMA发送完成: 清除忙标志 */
#ifdef USE_UART_DMA
        extern volatile uint8_t g_dma_tx_busy;
        g_dma_tx_busy = 0;
#endif
        /* 关闭DMA通道 (单次传输完成) */
        DMA_Cmd(DMA1_Channel4, DISABLE);
    }

    if (DMA_GetITStatus(DMA1_IT_TE4) != RESET) {
        DMA_ClearITPendingBit(DMA1_IT_TE4);
        /* DMA传输错误: 清除忙标志, 设置UART错误 */
#ifdef USE_UART_DMA
        extern volatile uint8_t g_dma_tx_busy;
        extern volatile uint8_t g_uart_error_flag;
        g_dma_tx_busy = 0;
        g_uart_error_flag = 1;
#endif
        DMA_Cmd(DMA1_Channel4, DISABLE);
    }
}
