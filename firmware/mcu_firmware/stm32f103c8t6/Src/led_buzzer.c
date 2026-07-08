/* led_buzzer.c — LED指示灯 + 蜂鸣器多模式告警 非阻塞实现 (StdPeriph)
 * 【硬件基准 2026-06-29】:
 *   蜂鸣器: PB0, 有源低电平触发(ON=Bit_RESET), 默认高电平(关闭)
 *   LED1(红): PA1, 共阴高电平点亮(ON=Bit_SET), 默认低电平(熄灭)
 *   LED2(绿): PB1, 共阴高电平点亮(ON=Bit_SET), 默认低电平(熄灭)
 *
 *   全部非阻塞: 主循环每10ms调用Update函数驱动状态机
 */
#include "main.h"
#include "led_buzzer.h"

/* ---- 基础IO (对照硬件基准) ---- */
/* 【HW】PA1=LED1红: 高电平点亮, 低电平熄灭 */
void LED_Red_On(void)   { GPIO_SetBits(GPIOA, GPIO_Pin_1);   }
void LED_Red_Off(void)  { GPIO_ResetBits(GPIOA, GPIO_Pin_1); }

/* 【HW】PB1=LED2绿: 高电平点亮, 低电平熄灭 */
void LED_Green_On(void)  { GPIO_SetBits(GPIOB, GPIO_Pin_1);   }
void LED_Green_Off(void) { GPIO_ResetBits(GPIOB, GPIO_Pin_1); }

/* 【HW】PB0=蜂鸣器: 低电平触发鸣叫, 高电平关闭 */
void Buzzer_On(void)     { GPIO_ResetBits(GPIOB, GPIO_Pin_0); }
void Buzzer_Off(void)    { GPIO_SetBits(GPIOB, GPIO_Pin_0);   }

/* ================================================================
   蜂鸣器模式状态机 (非阻塞)
   ================================================================ */
#define BUZZER_AUTO_TIMEOUT_MS  10000u

typedef struct {
    uint8_t  active;
    uint8_t  phase;
    uint8_t  total_beats;
    uint16_t on_ms;
    uint16_t off_ms;
    uint32_t next_tick;
    uint8_t  buzzer_on;
    uint32_t start_tick;
    uint32_t timeout_ms;
} BuzzerState;

static BuzzerState g_buzzer = {0};

void Buzzer_StartPattern(BuzzerPattern pattern) {
    g_buzzer.active = 1;
    g_buzzer.phase  = 0;
    g_buzzer.buzzer_on = 0;
    switch (pattern) {
    case BUZZER_PATTERN_LIGHT:
        g_buzzer.total_beats = 1;
        g_buzzer.on_ms  = 200;
        g_buzzer.off_ms = 200;
        break;
    case BUZZER_PATTERN_NORMAL:
        g_buzzer.total_beats = 2;
        g_buzzer.on_ms  = 200;
        g_buzzer.off_ms = 200;
        break;
    case BUZZER_PATTERN_SERIOUS:
    default:
        g_buzzer.total_beats = 3;
        g_buzzer.on_ms  = 500;
        g_buzzer.off_ms = 200;
        break;
    }
    g_buzzer.next_tick  = GetTick() + g_buzzer.on_ms;
    g_buzzer.start_tick = GetTick();
    g_buzzer.timeout_ms = BUZZER_AUTO_TIMEOUT_MS;
    Buzzer_On();
    g_buzzer.buzzer_on = 1;
}

void Buzzer_PatternUpdate(void) {
    if (!g_buzzer.active) return;
    uint32_t now = GetTick();

    if (g_buzzer.timeout_ms > 0
        && (uint32_t)(now - g_buzzer.start_tick) >= g_buzzer.timeout_ms) {
        Buzzer_StopPattern();
        return;
    }

    if ((uint32_t)(now - g_buzzer.next_tick) >= 0x80000000) return;

    if (g_buzzer.buzzer_on) {
        Buzzer_Off();
        g_buzzer.buzzer_on = 0;
        g_buzzer.phase++;
        if (g_buzzer.phase >= g_buzzer.total_beats) {
            g_buzzer.active = 0;
            return;
        }
        g_buzzer.next_tick = now + g_buzzer.off_ms;
    } else {
        Buzzer_On();
        g_buzzer.buzzer_on = 1;
        g_buzzer.next_tick = now + g_buzzer.on_ms;
    }
}

void Buzzer_StopPattern(void) {
    g_buzzer.active = 0;
    Buzzer_Off();
}

uint8_t Buzzer_IsPatternRunning(void) {
    return g_buzzer.active;
}

/* ================================================================
   灯光告警模式状态机 (非阻塞)
   ================================================================ */
#define LIGHT_ALARM_TIMEOUT_MS 10000u

typedef struct {
    uint8_t  active;
    uint8_t  mode;
    uint8_t  blink_phase;
    uint32_t next_tick;
    uint32_t start_tick;
    uint32_t timeout_ms;
} LightAlarmState;

static LightAlarmState g_light_alarm = {0};

void LightAlarm_SetMode(LightAlarmMode mode) {
    LED_Red_Off();
    LED_Green_Off();
    g_light_alarm.active = 1;
    g_light_alarm.mode   = mode;
    g_light_alarm.blink_phase = 0;
    g_light_alarm.next_tick  = GetTick() + 500;
    g_light_alarm.start_tick = GetTick();
    g_light_alarm.timeout_ms = LIGHT_ALARM_TIMEOUT_MS;

    switch (mode) {
    case LIGHT_MODE_NORMAL:
        LED_Green_On();
        break;
    case LIGHT_MODE_DEFECT:
        LED_Red_On();
        LED_Green_On();
        break;
    case LIGHT_MODE_SERIOUS:
        LED_Red_On();
        break;
    case LIGHT_MODE_STANDBY:
    default:
        LED_Green_On();
        g_light_alarm.active = 0;
        g_light_alarm.timeout_ms = 0;
        break;
    }
}

void LightAlarm_Update(void) {
    if (!g_light_alarm.active) return;
    uint32_t now = GetTick();

    if (g_light_alarm.timeout_ms > 0
        && (uint32_t)(now - g_light_alarm.start_tick) >= g_light_alarm.timeout_ms) {
        LightAlarm_Stop();
        return;
    }

    if ((uint32_t)(now - g_light_alarm.next_tick) >= 0x80000000) return;

    g_light_alarm.next_tick = now + 500;
    g_light_alarm.blink_phase = !g_light_alarm.blink_phase;

    if (g_light_alarm.mode == LIGHT_MODE_NORMAL) {
        g_light_alarm.blink_phase ? LED_Green_On() : LED_Green_Off();
    } else if (g_light_alarm.mode == LIGHT_MODE_SERIOUS) {
        g_light_alarm.blink_phase ? LED_Red_On() : LED_Red_Off();
    } else if (g_light_alarm.mode == LIGHT_MODE_DEFECT) {
        if (g_light_alarm.blink_phase) {
            LED_Red_On();
            LED_Green_On();
        } else {
            LED_Red_Off();
            LED_Green_Off();
        }
    }
}

void LightAlarm_Stop(void) {
    g_light_alarm.active = 0;
    LED_Red_Off();
    LED_Green_On();
}

/* [Fix C-4] 复位剔除锁定状态: 停止蜂鸣器+恢复灯光待机 */
void LedBuzzer_ResetRejectLock(void) {
    Buzzer_StopPattern();
    LightAlarm_Stop();
}

/* 【M-05修复】蜂鸣器自检 */
// Audit Fix: [P2-5] 推挽输出引脚使用GPIO_ReadOutputDataBit而非GPIO_ReadInputDataBit
int Buzzer_SelfTest(void) {
    uint8_t saved = (GPIO_ReadOutputDataBit(GPIOB, GPIO_Pin_0) == Bit_SET) ? 1 : 0;

    Buzzer_On();
    Delay_ms(1);
    uint8_t on_state = (GPIO_ReadOutputDataBit(GPIOB, GPIO_Pin_0) == Bit_SET) ? 1 : 0; // Audit Fix: [P2-5]

    Buzzer_Off();
    Delay_ms(1);
    uint8_t off_state = (GPIO_ReadOutputDataBit(GPIOB, GPIO_Pin_0) == Bit_SET) ? 1 : 0; // Audit Fix: [P2-5]

    /* 恢复原始状态 */
    if (saved) GPIO_SetBits(GPIOB, GPIO_Pin_0);
    else       GPIO_ResetBits(GPIOB, GPIO_Pin_0);

    return (on_state == 0 && off_state == 1) ? 1 : 0;
}
