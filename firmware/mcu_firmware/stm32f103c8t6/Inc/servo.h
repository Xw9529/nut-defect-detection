#ifndef SERVO_H
#define SERVO_H
#include <stdint.h>

/* ================================================================
   servo.h — MG996R双舵机控制 (StdPeriph)
   【硬件基准】:
     Servo1: PB6, TIM4_CH1, 50Hz, 500~2500μs (0°~180°)
     Servo2: PB7, TIM4_CH2, 50Hz, 500~2500μs (0°~180°)
   ================================================================ */

void Servo_Init(void);
/* [Fault2-Fix] 双舵机独立控制: Servo1(PB6)=严重缺陷剔除, Servo2(PB7)=一般缺陷剔除 */
void Servo_SetAngle1(uint8_t angle);  /* 0~180°, 仅控制 Servo1 (PB6/TIM4_CH1) */
void Servo_SetAngle2(uint8_t angle);  /* 0~180°, 仅控制 Servo2 (PB7/TIM4_CH2) */
void Servo_SetAngle(uint8_t angle);   /* 兼容旧接口: 双舵机同步同角度 */
int  Servo_SelfTest(void);           /* 舵机自检: 验证TIM4 PWM通道 */

#endif
