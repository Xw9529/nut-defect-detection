/**
  ******************************************************************************
  * @file    stm32f1xx_hal_conf.h — HAL 模块剪裁配置
  * @brief   STM32F103C8T6 (64KB Flash / 20KB RAM) HAL 模块开关
  *          仅启用: GPIO/UART/TIM/IWDG/DMA/RCC/FLASH/PWR/CORTEX
  * @source  STM32CubeF1 官方模板适配
  ******************************************************************************
  */
#ifndef __STM32F1xx_HAL_CONF_H
#define __STM32F1xx_HAL_CONF_H

/* 设备头 (include guard 防止与 stm32f1xx_hal.h 重复包含) */
#include "stm32f1xx.h"

#ifdef __cplusplus
 extern "C" {
#endif

/* ==================== 模块开关 ==================== */
#define HAL_MODULE_ENABLED
#define HAL_GPIO_MODULE_ENABLED
#define HAL_UART_MODULE_ENABLED
#define HAL_TIM_MODULE_ENABLED
#define HAL_IWDG_MODULE_ENABLED
#define HAL_DMA_MODULE_ENABLED
#define HAL_RCC_MODULE_ENABLED
#define HAL_FLASH_MODULE_ENABLED
#define HAL_PWR_MODULE_ENABLED
#define HAL_CORTEX_MODULE_ENABLED

/* ---- 未启用模块 (节省 Flash) ---- */
/* #define HAL_I2C_MODULE_ENABLED */  /* ⚠️ I2C 驱动文件未到位, 暂用软件I2C */
/* #define HAL_ADC_MODULE_ENABLED */
/* #define HAL_CAN_MODULE_ENABLED */
/* #define HAL_SPI_MODULE_ENABLED */
/* #define HAL_RTC_MODULE_ENABLED */

/* ==================== 时钟频率 ==================== */
#define  HSE_VALUE    ((uint32_t)8000000)   /* 外部 8MHz 晶振 */
#define  HSI_VALUE    ((uint32_t)8000000)   /* 内部 8MHz RC */
#define  HSE_STARTUP_TIMEOUT   ((uint32_t)100)

/* ==================== SysTick 优先级 ==================== */
#define TICK_INT_PRIORITY  ((uint32_t)0)

/* ==================== 断言开关 ==================== */
#define USE_FULL_ASSERT  0U

#ifdef __cplusplus
}
#endif

#endif /* __STM32F1xx_HAL_CONF_H */
