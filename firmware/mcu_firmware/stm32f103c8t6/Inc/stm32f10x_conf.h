/**
  ******************************************************************************
  * @file    stm32f10x_conf.h — 标准外设库(StdPeriph) 模块配置
  * @brief   STM32F103C8T6 (64KB Flash / 20KB RAM) StdPeriph 模块开关
  *          本文件由 stm32f10x.h 末尾自动包含(条件: USE_STDPERIPH_DRIVER 已定义)
  * @source  STM32F10x_StdPeriph_Lib_V3.5.0 官方模板适配
  ******************************************************************************
  */
#ifndef __STM32F10x_CONF_H
#define __STM32F10x_CONF_H

/* ==================== 外设驱动头文件 ==================== */
/* GPIO — LED/蜂鸣器/传感器 数字IO */
#include "stm32f10x_gpio.h"

/* RCC — 复位与时钟控制 */
#include "stm32f10x_rcc.h"

/* TIM — 定时器 PWM / 时基 (TIM2/TIM3/TIM4) */
#include "stm32f10x_tim.h"

/* USART — 串口通信 (USART1) */
#include "stm32f10x_usart.h"

/* I2C — 硬件I2C2 (BH1750 条件编译路径) */
#include "stm32f10x_i2c.h"

/* IWDG — 独立看门狗 */
#include "stm32f10x_iwdg.h"

/* DMA — DMA1_CH4 USART1_TX 异步发送 */
#include "stm32f10x_dma.h"

/* FLASH — Flash 预取/等待周期配置 */
#include "stm32f10x_flash.h"

/* PWR — 电源控制(备份域访问) */
#include "stm32f10x_pwr.h"

/* EXTI — 外部中断(保留扩展) */
#include "stm32f10x_exti.h"

/* MISC — NVIC 优先级分组 / SysTick */
#include "misc.h"

/* ==================== 时钟频率 ==================== */
#define HSE_VALUE    ((uint32_t)8000000)   /* 外部 8MHz 晶振 */
#define HSI_VALUE    ((uint32_t)8000000)   /* 内部 8MHz RC */

/* ==================== 断言开关 ==================== */
/* #define USE_FULL_ASSERT    1U */
#define assert_param(expr)  ((void)0)

#endif /* __STM32F10x_CONF_H */
