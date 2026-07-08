/**
  ******************************************************************************
  * @file    stm32f1xx_it.h — StdPeriph 中断服务例程声明
  * @brief   声明 Cortex-M3 异常 / 外设中断处理函数
  *          适配 STM32F10x_StdPeriph_Lib_V3.5.0
  ******************************************************************************
  */
#ifndef __STM32F10x_IT_H
#define __STM32F10x_IT_H

#ifdef __cplusplus
 extern "C" {
#endif

/* ---- Cortex-M3 系统异常 ---- */
void NMI_Handler(void);
void HardFault_Handler(void);
void MemManage_Handler(void);
void BusFault_Handler(void);
void UsageFault_Handler(void);
void SVC_Handler(void);
void DebugMon_Handler(void);
void PendSV_Handler(void);
void SysTick_Handler(void);

/* ---- 外设中断 ---- */
void USART1_IRQHandler(void);
void TIM3_IRQHandler(void);
void DMA1_Channel4_IRQHandler(void);

#ifdef __cplusplus
}
#endif

#endif /* __STM32F10x_IT_H */
