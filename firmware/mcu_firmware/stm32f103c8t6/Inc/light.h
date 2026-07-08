#ifndef LIGHT_H
#define LIGHT_H
#include <stdint.h>

/* ================================================================
   light.h — BH1750光照传感器 + PA2单路MOSFET灯带PWM + 自动调光 (StdPeriph)
   【硬件基准】:
     BH1750:     PB10(SCL) + PB11(SDA)
     MOSFET灯带: PA2, TIM2_CH3, 1kHz PWM调光, 高电平导通

   【优化 2026-07-01】I2C双路径条件编译:
     USE_HW_I2C 开启 → STM32原生硬件I2C2外设 (PB10=SCL, PB11=SDA)
     USE_HW_I2C 关闭 → 软件模拟I2C (保留原实现, 一键回滚)
   ================================================================ */

/* ---- [优化] I2C双路径开关: 定义 USE_HW_I2C 启用硬件I2C2, 不定义则用软件I2C ---- */
/* Audit Fix: [P3-5] 统一使用USE_HW_I2C作为条件编译开关。
 *   当前默认未定义USE_HW_I2C → 编译软件I2C路径。
 *   若需启用硬件I2C2(PB10=SCL,PB11=SDA,400kHz), 取消下面注释:
 *   #define USE_HW_I2C */
/* [Fault3-Fix] 软件I2C路径修复:
 *   1) Light_GetLux 读取失败时不再锁死 g_last_lux=-1
 *   2) Light_AutoAdjust 动态响应实时光照, 不再固定PWM=50%
 *   3) BH1750连续失败时用上次有效lux值兜底, 恢复后自动接管 */

/* ---- 初始化 ---- */
void Light_Init(void);

/* ---- BH1750 ---- */
float   Light_GetLux(void);       /* 返回lux, 故障时返回-1.0 */
uint8_t Light_IsDeviceOk(void);   /* 1=BH1750正常 */

/* ---- [优化] I2C总线恢复 + 故障状态查询 ---- */
uint8_t Light_RecoverBus(void);   /* SCL脉冲死锁恢复, 成功返回1 */
uint8_t Light_IsBusLocked(void);  /* 1=总线死锁中 */
int     Light_GetFaultCount(void);/* 返回连续故障计数 */

/* ---- MOSFET PWM (单路, PA2) ---- */
void MOSFET_SetPWM(int pct);      /* pct 0~100 */
void MOSFET_Off(void);

/* ---- 自动/手动调光 ---- */
void Light_SetAuto(void);
void Light_SetManual(int pct);
void Light_Off(void);
void Light_AutoAdjust(void);
uint8_t Light_IsAuto(void);

int Light_SelfTest(void);

/* 自动调光阈值 (实际宏定义在 light.c 中) */
#define LIGHT_AUTO_LUX_HIGH   200.0f

/* BH1750 量程上限 */
#define BH1750_MAX_VALID_LUX   100000.0f
/* 重试配置 */
#define BH1750_MAX_RETRIES     3
#define BH1750_RETRY_DELAY_MS  10

/* 【HW】PWM参数: TIM2_CH3, PA2, 1kHz */
#define PWM_TIM2_PRESCALER    72u
#define PWM_TIM2_PERIOD       1000u
#define PWM_MAX_PCT           100u

extern volatile uint8_t g_last_lux_bright;

#endif
