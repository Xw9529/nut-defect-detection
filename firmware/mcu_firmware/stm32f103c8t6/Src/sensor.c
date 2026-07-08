/* sensor.c — 工件检测 & 过料计数 (StdPeriph Library V3.5.0)
 * 【硬件基准 2026-06-29】:
 *   TCRT5000: PA0, 上拉输入, 未遮挡=3.3V(高), 遮挡=<0.5V(低)
 *   槽型传感器: PA4, 上拉输入, 未遮挡=3.3V(高), 遮挡=<0.5V(低)
 *
 * 【优化 2026-07-01】TCRT5000 + 槽型传感器 多拍确认抗干扰升级:
 *   PA0(TCRT5000): TIM3 2ms周期采样 + 4级滑动窗口多拍确认
 *   PA4(槽型传感器): TIM3 2ms周期采样 + 4级滑动窗口多拍确认
 *     资源: TIM3(APB1 72MHz)→36分频=2MHz→ARR=3999→2ms周期更新中断
 */
#include "main.h"
#include "sensor.h"

/* ---- 全局状态 ---- */
static volatile uint8_t  s_workpiece_ready_flag = 0;
static volatile uint32_t s_slot_count           = 0;
static volatile uint32_t s_interference_count   = 0;

/* [优化] PA0 TCRT5000 多拍确认状态机 */
static volatile uint8_t  s_sample_low_cnt   = 0;
static volatile uint8_t  s_sample_high_cnt  = 0;
static volatile uint8_t  s_trigger_allowed  = 1;

/* 【H-02修复】PA4 槽型传感器 多拍确认 */
static volatile uint8_t  s_slot_low_cnt     = 0;
static volatile uint8_t  s_slot_high_cnt    = 0;
static volatile uint8_t  s_slot_trigger_ok  = 1;
static volatile uint32_t s_slot_interference = 0;

/* ================================================================
   Sensor_Init: PA0/PA4均为上拉输入, 由TIM3 ISR周期采样
   ================================================================ */
void Sensor_Init(void) {
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOA, ENABLE);

    /* PA0: 上拉输入, TCRT5000工件检测(由TIM3 ISR采样) */
    /* PA4: 上拉输入, 槽型传感器过料计数(由TIM3 ISR采样) */
    GPIO_InitTypeDef g;
    g.GPIO_Pin   = GPIO_Pin_0 | GPIO_Pin_4;
    g.GPIO_Mode  = GPIO_Mode_IPU;   /* 上拉输入 */
    g.GPIO_Speed = GPIO_Speed_2MHz;
    GPIO_Init(GPIOA, &g);

    /* [优化] TIM3中断优先级: 3 (采样中断, 不抢占通信) */
    NVIC_SetPriority(TIM3_IRQn, 3);
    NVIC_EnableIRQ(TIM3_IRQn);
}

/* ---- 过料计数 ---- */
uint32_t Sensor_GetSlotCount(void) {
    uint32_t cnt;
    __disable_irq();
    cnt = s_slot_count;
    __enable_irq();
    return cnt;
}

void Sensor_ClearSlotCount(void) {
    __disable_irq();
    s_slot_count = 0;
    __enable_irq();
}

/* ---- 工件到位标志 ---- */
uint8_t Sensor_ConsumeWorkpieceFlag(void) {
    __disable_irq();
    uint8_t flag = s_workpiece_ready_flag;
    s_workpiece_ready_flag = 0;
    __enable_irq();
    return flag;
}

/* [优化] 诊断接口 */
uint32_t Sensor_GetInterferenceCount(void) { return s_interference_count; }
void     Sensor_ClearInterferenceCount(void){ s_interference_count = 0; }
uint8_t  Sensor_GetRawPA0(void) {
    return (GPIO_ReadInputDataBit(GPIOA, GPIO_Pin_0) == Bit_SET) ? 1 : 0;
}
uint32_t Sensor_GetSlotInterferenceCount(void) { return s_slot_interference; }
void     Sensor_ClearSlotInterferenceCount(void){ s_slot_interference = 0; }
uint8_t  Sensor_GetRawPA4(void) {
    return (GPIO_ReadInputDataBit(GPIOA, GPIO_Pin_4) == Bit_SET) ? 1 : 0;
}

/* 传感器自检状态码 */
int Sensor_SelfTest(void) {
    uint8_t pa0 = (GPIO_ReadInputDataBit(GPIOA, GPIO_Pin_0) == Bit_SET) ? 1 : 0;
    uint8_t pa4 = (GPIO_ReadInputDataBit(GPIOA, GPIO_Pin_4) == Bit_SET) ? 1 : 0;
    return pa0 + pa4;  /* 2=全部空闲, 1=部分遮挡, 0=全部低(疑似故障) */
}

/* ================================================================
   [优化] TIM3 更新中断回调 — 每2ms执行, 实现PA0+PA4双通道多拍确认
   由 stm32f1xx_it.c 中 TIM3_IRQHandler 调用 (已清除中断标志)
   ================================================================ */
void TIM3_IRQ_Callback(void) {
    /* ---- PA0: TCRT5000 工件到位检测 ---- */
    uint8_t pa0_level = (GPIO_ReadInputDataBit(GPIOA, GPIO_Pin_0) == Bit_RESET) ? 0 : 1;

    if (pa0_level == 0) {  /* PA0低: 检测到反射(工件到位) */
        s_sample_low_cnt++;
        s_sample_high_cnt = 0;

        if (s_sample_low_cnt >= SENSOR_CONFIRM_COUNT) {
            if (s_trigger_allowed) {
                s_workpiece_ready_flag = 1;
                s_trigger_allowed = 0;
            }
            s_sample_low_cnt = SENSOR_CONFIRM_COUNT;
        }
    } else {   /* PA0高: 无反射(工件移开或空闲) */
        if (s_sample_low_cnt > 0 && s_sample_low_cnt < SENSOR_CONFIRM_COUNT) {
            s_interference_count++;
        }
        s_sample_low_cnt = 0;
        s_sample_high_cnt++;

        if (s_sample_high_cnt >= SENSOR_RECOVER_COUNT) {
            s_trigger_allowed = 1;
            s_sample_high_cnt = SENSOR_RECOVER_COUNT;
        }
    }

    /* ---- 【H-02修复】PA4: 槽型传感器过料计数 ---- */
    uint8_t pa4_level = (GPIO_ReadInputDataBit(GPIOA, GPIO_Pin_4) == Bit_RESET) ? 0 : 1;

    if (pa4_level == 0) {  /* PA4低: 工件遮挡槽型传感器 */
        s_slot_low_cnt++;
        s_slot_high_cnt = 0;

        if (s_slot_low_cnt >= SENSOR_CONFIRM_COUNT) {
            if (s_slot_trigger_ok) {
                s_slot_count++;
                s_slot_trigger_ok = 0;
            }
            s_slot_low_cnt = SENSOR_CONFIRM_COUNT;
        }
    } else {   /* PA4高: 无遮挡 */
        if (s_slot_low_cnt > 0 && s_slot_low_cnt < SENSOR_CONFIRM_COUNT) {
            s_slot_interference++;
        }
        s_slot_low_cnt = 0;
        s_slot_high_cnt++;

        if (s_slot_high_cnt >= SENSOR_RECOVER_COUNT) {
            s_slot_trigger_ok = 1;
            s_slot_high_cnt = SENSOR_RECOVER_COUNT;
        }
    }
}
