#ifndef LED_BUZZER_H
#define LED_BUZZER_H
#include <stdint.h>

/* ================================================================
   led_buzzer.h — LED指示灯 + 蜂鸣器多模式告警 (StdPeriph)
   【硬件基准】:
     LED1(红): PA1, 共阴接法, 高电平点亮, 初始化默认熄灭
     LED2(绿): PB1, 共阴接法, 高电平点亮, 初始化默认熄灭
     蜂鸣器:    PB0, 有源低电平触发, 初始化默认输出高电平(关闭)

   【竞赛加分1.5】分级蜂鸣告警模式:
     BUZZER_PATTERN_SERIOUS: 急促长鸣(500ms on/200ms off ×3)
     BUZZER_PATTERN_NORMAL:  短鸣2次(200ms on/200ms off ×2)
     BUZZER_PATTERN_LIGHT:   短鸣1次
   ================================================================ */

/* ---- 基础IO操作 ---- */
void LED_Red_On(void);    void LED_Red_Off(void);
void LED_Green_On(void);  void LED_Green_Off(void);
void Buzzer_On(void);     void Buzzer_Off(void);

/* ---- 多模式蜂鸣告警 ---- */
typedef enum {
    BUZZER_PATTERN_LIGHT   = 0,  /* 轻微: 短鸣1次 200ms */
    BUZZER_PATTERN_NORMAL  = 1,  /* 普通: 短鸣2次 200ms×2 */
    BUZZER_PATTERN_SERIOUS = 2   /* 严重: 急促长鸣 500ms×3 */
} BuzzerPattern;

void Buzzer_StartPattern(BuzzerPattern pattern);
void Buzzer_PatternUpdate(void);
void Buzzer_StopPattern(void);
uint8_t Buzzer_IsPatternRunning(void);
int Buzzer_SelfTest(void);

/* ---- 灯光联动模式 ---- */
typedef enum {
    LIGHT_MODE_NORMAL     = 0,  /* 正常品: 绿灯闪烁 (500ms on/off) */
    LIGHT_MODE_DEFECT     = 1,  /* 普通缺陷: 黄灯=红+绿同时亮 */
    LIGHT_MODE_SERIOUS    = 2,  /* 严重缺陷: 红灯闪烁+蜂鸣 */
    LIGHT_MODE_STANDBY    = 3   /* 待机: 绿灯常亮 */
} LightAlarmMode;

void LightAlarm_SetMode(LightAlarmMode mode);
void LightAlarm_Update(void);
void LightAlarm_Stop(void);

/* [Fix C-4] 复位剔除锁定: 停止蜂鸣器+恢复灯光待机 */
void LedBuzzer_ResetRejectLock(void);

#endif
