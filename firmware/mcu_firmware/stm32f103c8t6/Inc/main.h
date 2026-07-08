#ifndef __MAIN_H
#define __MAIN_H

/* ================================================================
   main.h — STM32F103C8T6 主程序头文件 (StdPeriph Library V3.5.0)
   芯片型号宏 STM32F10X_MD 必须在编译器中全局定义(Keil → C/C++ → Define),
   不得在此处定义, 因为 stm32f10x.h 必须在包含前看到此宏。

   【硬件基准 2026-06-29】:
     USART1:  PA9(TX) PA10(RX), 115200/8N1
     LED1(红): PA1, 高电平点亮
     LED2(绿): PB1, 高电平点亮
     蜂鸣器:    PB0, 低电平触发
     舵机1/2:   PB6/PB7, TIM4_CH1/CH2, 50Hz
     TCRT5000:  PA0, TIM3 2ms周期采样 + 4级多拍确认, 上拉输入
     槽型:      PA4, TIM3 2ms周期采样 + 4级多拍确认, 上拉输入
     MOSFET:    PA2, TIM2_CH3, 1kHz PWM
     BH1750:    PB10(SCL) PB11(SDA), HW/SW I2C双路径

   【优化 2026-07-01】:
     + I2C2硬件外设驱动(条件编译 USE_HW_I2C)
     + TIM3多拍确认抗干扰(传感器采样)
     + DMA1_CH4异步发送 USART1_TX (条件编译 USE_UART_DMA)
   ================================================================ */

#include "stm32f10x.h"   /* 标准外设库主头 → 自动包含 stm32f10x_conf.h */

/* ================================================================
   DWT (Data Watchpoint and Trace) 寄存器定义补充
   StdPeriph V3.5.0 自带的 core_cm3.h (CMSIS V3) 不包含 DWT 结构体,
   仅有 CoreDebug。此处按 Cortex-M3 技术参考手册 §D.3 补齐 DWT 外设
   寄存器映射及 CYCCNT 使能位, 供 main.c/light.c 的微秒级延时使用。
   ================================================================ */
typedef struct {
    __IO uint32_t CTRL;       /* 0x0000: Control Register */
    __IO uint32_t CYCCNT;     /* 0x0004: Cycle Count Register */
    __IO uint32_t CPICNT;     /* 0x0008: CPI Count Register */
    __IO uint32_t EXCCNT;     /* 0x000C: Exception Overhead Count Register */
    __IO uint32_t SLEEPCNT;   /* 0x0010: Sleep Count Register */
    __IO uint32_t LSUCNT;     /* 0x0014: LSU Count Register */
    __IO uint32_t FOLDCNT;    /* 0x0018: Folded-instruction Count Register */
    __IO uint32_t PCSR;       /* 0x001C: Program Counter Sample Register */
} DWT_Type;

#define DWT_BASE                (0xE0001000UL)
#define DWT                     ((DWT_Type *) DWT_BASE)

#define DWT_CTRL_CYCCNTENA_Pos   0
#define DWT_CTRL_CYCCNTENA_Msk  (1UL << DWT_CTRL_CYCCNTENA_Pos)

/* ---- 全局函数声明 ---- */
void SystemClock_Config(void);
void Delay_ms(uint32_t ms);
uint32_t GetTick(void);

void MX_DMA_Init(void);          /* [优化] DMA1_CH4 → USART1_TX */
void MX_GPIO_Init(void);
void MX_USART1_UART_Init(void);
void MX_TIM2_Init(void);         /* TIM2_CH3=PA2 MOSFET PWM 1kHz */
void MX_TIM3_Init(void);         /* [优化] TIM3 2ms定时采样 PA0 TCRT5000 */
void MX_TIM4_Init(void);         /* TIM4_CH1=PB6 Servo1, TIM4_CH2=PB7 Servo2 */
void MX_IWDG_Init(void);

/* [优化] I2C2初始化 */
void MX_I2C2_Init(void);
void MX_I2C2_Init_gpio(void);

/* ---- 全局 SysTick 时基(替代 HAL_GetTick) ---- */
extern volatile uint32_t uwTick;

/* ---- 串口日志接口 ---- */
void log_printf(const char* level, const char* module, uint16_t err_code,
                const char* fmt, ...);

#endif
