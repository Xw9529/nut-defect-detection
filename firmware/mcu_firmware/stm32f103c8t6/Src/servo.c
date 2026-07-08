/* servo.c — MG996R双舵机控制 (StdPeriph Library V3.5.0)
 * 【硬件基准 2026-06-29】:
 *   Servo1: PB6, TIM4_CH1, 50Hz PWM, 500us(0°)~2500us(180°)
 *   Servo2: PB7, TIM4_CH2, 50Hz PWM, 500us(0°)~2500us(180°)
 *
 * 【PWM参数推导】:
 *   时钟链: HSE 8MHz → PLL×9=72MHz → TIM4_CLK=72MHz (APB1分频≠1时×2)
 *   预分频: PSC=72-1 → CK_CNT = 72MHz/72 = 1MHz  (每1us计1个数)
 *   自动重载: ARR=20000-1 → PWM频率 = 1MHz/20000 = 50Hz
 *   线性映射: CCR = 500 + angle × (2500-500)/180
 */
#include "main.h"
#include "servo.h"

void Servo_Init(void) {
    /* [Fault2-Fix] TIM4 通用定时器无 BDTR 寄存器。
     *   原 TIM_CtrlPWMOutputs(TIM4) 写入不存在地址导致 PWM 关断。
     *   正确做法: TIM_CCxCmd 使能各通道 + TIM_Cmd 启动计数器。 */
    TIM_CCxCmd(TIM4, TIM_Channel_1, TIM_CCx_Enable);  /* PB6=Servo1 严重缺陷 */
    TIM_CCxCmd(TIM4, TIM_Channel_2, TIM_CCx_Enable);  /* PB7=Servo2 一般缺陷 */
    TIM_Cmd(TIM4, ENABLE);  /* 启动 50Hz PWM 计数器 */
}

/* [Fault2-Fix] Servo1 独立控制: 仅写 TIM4_CH1(PB6), 用于严重缺陷剔除 */
void Servo_SetAngle1(uint8_t a) {
    if (a > 180) a = 180;
    uint16_t pulse = 500 + (uint32_t)a * 2000 / 180;
    TIM_SetCompare1(TIM4, pulse);
}

/* [Fault2-Fix] Servo2 独立控制: 仅写 TIM4_CH2(PB7), 用于一般缺陷剔除 */
void Servo_SetAngle2(uint8_t a) {
    if (a > 180) a = 180;
    uint16_t pulse = 500 + (uint32_t)a * 2000 / 180;
    TIM_SetCompare2(TIM4, pulse);
}

/* Servo_SetAngle: 兼容旧接口 — 双舵机同步同角度 */
void Servo_SetAngle(uint8_t a) {
    if (a > 180) a = 180;
    uint16_t pulse = 500 + (uint32_t)a * 2000 / 180;
    TIM_SetCompare1(TIM4, pulse);
    TIM_SetCompare2(TIM4, pulse);
}

/* 【M-05修复】舵机自检 */
int Servo_SelfTest(void) {
    uint16_t saved_ccr1 = TIM_GetCapture1(TIM4);
    uint16_t saved_ccr2 = TIM_GetCapture2(TIM4);

    /* 检查1: TIM4计数器是否在运行 */
    uint32_t cnt1 = TIM_GetCounter(TIM4);
    uint32_t cnt2 = TIM_GetCounter(TIM4);
    if (cnt1 == cnt2) {
        return 0;  /* 计数器未运行 */
    }

    /* 检查2: CCR寄存器可写可读 */
    uint16_t test_pulse = 1500;
    TIM_SetCompare1(TIM4, test_pulse);
    TIM_SetCompare2(TIM4, test_pulse);
    uint16_t read_ccr1 = TIM_GetCapture1(TIM4);
    uint16_t read_ccr2 = TIM_GetCapture2(TIM4);

    /* 恢复原始角度 */
    TIM_SetCompare1(TIM4, saved_ccr1);
    TIM_SetCompare2(TIM4, saved_ccr2);

    return (read_ccr1 == test_pulse && read_ccr2 == test_pulse) ? 1 : 0;
}
