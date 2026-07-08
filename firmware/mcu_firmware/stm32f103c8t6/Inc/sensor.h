#ifndef SENSOR_H
#define SENSOR_H
#include "stm32f10x.h"   /* StdPeriph: 替代 stm32f1xx_hal.h */

/* ================================================================
   sensor.h — 工件检测 & 过料计数模块 (StdPeriph)
   【硬件基准】:
     TCRT5000工件检测: PA0, TIM3 2ms定时采样 + 4级多拍确认
    槽型传感器过料计数: PA4, TIM3 2ms定时采样 + 4级多拍确认

   【优化 2026-07-01】多拍确认抗干扰机制:
     TIM3每2ms采样PA0电平 → 4级滑动窗口 → 连续4低→有效触发
     触发后连续4高→允许下次触发 (防工件停留反复触发)
     干扰统计: 记录单次毛刺次数(未满足连续4拍即恢复的跳变)
   ================================================================ */

/* ---- [优化] 定时器采样参数 (可通过宏调整) ---- */
#define SENSOR_SAMPLE_PERIOD_MS    2    /* TIM3采样周期 2ms */
#define SENSOR_CONFIRM_COUNT       4    /* 连续N次低电平→触发 */
#define SENSOR_RECOVER_COUNT       4    /* 连续N次高电平→允许下次触发 */

/* ---- 基础API (接口完全兼容) ---- */
void Sensor_Init(void);

uint32_t Sensor_GetSlotCount(void);
void     Sensor_ClearSlotCount(void);
uint8_t  Sensor_ConsumeWorkpieceFlag(void);  /* 1=工件触发, 消费后清零 */

int      Sensor_SelfTest(void);       /* 返回2=全部空闲, 1=部分遮挡(BUSY), 0=全部低(疑似故障) */

/* ---- [优化] 传感器诊断接口 ---- */
uint32_t Sensor_GetInterferenceCount(void);  /* PA0 TCRT5000 毛刺干扰累计计数 */
void     Sensor_ClearInterferenceCount(void);
uint8_t  Sensor_GetRawPA0(void);             /* 读取PA0当前电平(调试用) */
/* 【H-02修复】PA4槽型传感器诊断接口 */
uint32_t Sensor_GetSlotInterferenceCount(void);  /* PA4 槽型传感器毛刺干扰累计 */
void     Sensor_ClearSlotInterferenceCount(void);
uint8_t  Sensor_GetRawPA4(void);             /* 读取PA4当前电平(调试用) */

/* StdPeriph TIM3 更新中断回调 (供 stm32f1xx_it.c 中 TIM3_IRQHandler 调用) */
void TIM3_IRQ_Callback(void);

#endif
