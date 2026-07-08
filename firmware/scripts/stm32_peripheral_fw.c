/*
 * stm32_peripheral_fw.c — STM32 极简串口指令解析固件
 * ============================================================
 * 硬件: STM32F103C8T6 最小系统板（或其他 STM32 系列）
 * 环境: STM32CubeMX + HAL 库
 * 连接: RK3588 /dev/ttyS4 TX/RX ↔ STM32 USART1 RX/TX
 *       波特率 115200 / 8N1
 *
 * 【修复N-P1-6：引脚定义已同步为2026-07主固件实际接线】
 * 外设引脚（与mcu_firmware主工程一致）:
 *   LED_RED    → PA1 (高有效)
 *   LED_GREEN  → PB1 (高有效)
 *   BUZZER     → PB0 (低有效)
 *   SERVO1     → PB6 (TIM4_CH1 PWM, 50Hz)
 *   SERVO2     → PB7 (TIM4_CH2 PWM, 50Hz)
 *
 * 协议格式（XOR校验和, 换行符 \n 结束）:
 *   指令: CMD:ARGS:CS\n  其中CS=XOR(CMD:ARGS)的2位十六进制小写
 *   响应: ACK:PAYLOAD:CS\n 或 NAK:REASON:CS\n
 *
 * 编译: STM32CubeIDE / arm-none-eabi-gcc
 * ============================================================
 */

#include "main.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

/* ---- 外设引脚定义（修复N-P1-6：同步为2026-07主固件实际接线） ---- */
#define LED_RED_PORT    GPIOA
#define LED_RED_PIN     GPIO_PIN_1      /* PA1: 红色LED, 高有效 */
#define LED_GREEN_PORT  GPIOB
#define LED_GREEN_PIN   GPIO_PIN_1      /* PB1: 绿色LED, 高有效 */
#define BUZZER_PORT     GPIOB
#define BUZZER_PIN      GPIO_PIN_0      /* PB0: 蜂鸣器, 低有效 */

/* ---- 全局变量 ---- */
UART_HandleTypeDef huart1;   // USART1: 与 RK3588 通信
TIM_HandleTypeDef  htim4;    // TIM4: 舵机 PWM (修复N-P1-6)
char  rx_buf[128];           // 接收缓冲区
uint8_t rx_idx = 0;

/* ---- 舵机 PWM 设置 (TIM4 CH1/CH2, 50Hz, 0.5ms~2.5ms) [修复N-P1-6] ---- */
void Servo_SetAngle(uint8_t channel, uint8_t angle) {
    if (angle > 180) angle = 180;
    // 0°=500us, 180°=2500us, ARR=19999(20ms周期)
    uint16_t pulse = 500 + (angle * 2000 / 180);  // 500~2500
    if (channel == 1)
        __HAL_TIM_SET_COMPARE(&htim4, TIM_CHANNEL_1, pulse);
    else if (channel == 2)
        __HAL_TIM_SET_COMPARE(&htim4, TIM_CHANNEL_2, pulse);
}

/* ---- XOR 校验和计算 ---- */
/* 修复P1-9：添加XOR校验和协议，与当前RK3588上位机协议完全匹配。
 *   协议格式: CMD:ARGS:CS\n 其中CS=2位十六进制小写XOR校验和
 *   响应格式: ACK:PAYLOAD:CS\n 或 NAK:REASON:CS\n */
static uint8_t calc_xor(const char* s, int len) {
    uint8_t cs = 0;
    for (int i = 0; i < len; i++) cs ^= (uint8_t)s[i];
    return cs;
}

/* 发送带XOR校验和的响应 */
static void uart_tx_response(const char* prefix, const char* msg) {
    char buf[128];
    int len = snprintf(buf, sizeof(buf), "%s:%s", prefix, msg);
    uint8_t cs = calc_xor(buf, len);
    len += snprintf(buf + len, sizeof(buf) - len, ":%02x\n", cs);
    HAL_UART_Transmit(&huart1, (uint8_t*)buf, len, 100);
}

/* ---- 指令解析 (带XOR校验和验证) ---- */
void ParseCommand(const char* raw_line) {
    /* 修复P1-9：提取并验证XOR校验和 */
    char cmd[128];
    strncpy(cmd, raw_line, sizeof(cmd) - 1);
    cmd[sizeof(cmd) - 1] = '\0';

    /* 查找最后一个冒号 → 校验和 */
    int total_len = strlen(cmd);
    char* last_colon = NULL;
    for (int i = 0; i < total_len; i++) {
        if (cmd[i] == ':') last_colon = cmd + i;
    }
    if (!last_colon || strlen(last_colon + 1) != 2) {
        uart_tx_response("NAK", "CS_MISSING");
        return;
    }

    /* 验证校验和 */
    int payload_len = (int)(last_colon - cmd);
    unsigned int expected_cs;
    sscanf(last_colon + 1, "%02x", &expected_cs);
    uint8_t actual_cs = calc_xor(cmd, payload_len);
    if ((uint8_t)expected_cs != actual_cs) {
        char reason[32];
        snprintf(reason, sizeof(reason), "CS_FAIL:exp=%02x", actual_cs);
        uart_tx_response("NAK", reason);
        return;
    }
    cmd[payload_len] = '\0';  /* 截断校验和，保留纯命令 */

    // 格式: LED:1:ON  /  SERVO:2:90  /  BUZZER:ON
    if (strncmp(cmd, "LED:", 4) == 0) {
        int ch = atoi(cmd + 4);          // 通道号
        const char* state = strchr(cmd, ':');
        if (state) state = strchr(state + 1, ':');
        if (state) {
            state++;  // 跳过冒号
            GPIO_PinState val = (strncmp(state, "ON", 2) == 0) ? GPIO_PIN_SET : GPIO_PIN_RESET;
            if (ch == 1) HAL_GPIO_WritePin(LED_RED_PORT,   LED_RED_PIN,   val);
            if (ch == 2) HAL_GPIO_WritePin(LED_GREEN_PORT, LED_GREEN_PIN, val);
        }
    }
    else if (strncmp(cmd, "SERVO:", 6) == 0) {
        // Audit Fix: [P0-1] SERVO通道映射与MCU固件对齐 — LEVEL语义(LEVEL=2→Servo1 NG仓, LEVEL=1→Servo2 次品仓)
        //   上位机serial_peripheral_ctrl.cpp rejectByLevel()发送: level=2→SERVO:2, level=1→SERVO:1
        //   MCU固件 uart_parse.c: level=2→Servo_SetAngle1(PB6), level=1→Servo_SetAngle2(PB7)
        //   此脚本原本使用CHANNEL语义(CH1→Servo1, CH2→Servo2)，与MCU固件LEVEL映射相反
        int level = atoi(cmd + 6);
        int ang   = atoi(strrchr(cmd, ':') + 1);
        if (level == 2)
            Servo_SetAngle(1, ang);   /* LEVEL=2(严重)→Servo1(PB6) NG仓 */
        else
            Servo_SetAngle(2, ang);   /* LEVEL=1(一般)→Servo2(PB7) 次品仓 */
    }
    else if (strncmp(cmd, "BUZZER:", 7) == 0) {
        // Audit Fix: [P0-2] 蜂鸣器极性修复 — PB0为低电平有效(LOW=ON, HIGH=OFF)
        //   原代码极性反转: ON→HIGH(实际关闭), OFF→LOW(实际打开)
        const char* state = cmd + 7;
        if (strncmp(state, "ON", 2) == 0)
            HAL_GPIO_WritePin(BUZZER_PORT, BUZZER_PIN, GPIO_PIN_RESET);   // LOW=蜂鸣器ON
        else
            HAL_GPIO_WritePin(BUZZER_PORT, BUZZER_PIN, GPIO_PIN_SET);     // HIGH=蜂鸣器OFF
    }
}

/* ---- UART 接收中断回调（逐字节接收，换行符触发解析） ---- */
void HAL_UART_RxCpltCallback(UART_HandleTypeDef *huart) {
    if (huart->Instance != USART1) return;

    uint8_t ch;
    HAL_UART_Receive_IT(&huart1, &ch, 1);  // 重新使能接收中断

    if (ch == '\n' || ch == '\r') {
        if (rx_idx > 0) {
            rx_buf[rx_idx] = '\0';
            ParseCommand(rx_buf);
            rx_idx = 0;
        }
    } else if (rx_idx < sizeof(rx_buf) - 1) {
        rx_buf[rx_idx++] = (char)ch;
    }
}

/* ---- 初始化（CubeMX 自动生成，此处仅补充外设初始化 GPIO） ---- */
void Peripheral_Init(void) {
    // GPIO 初始化 [修复N-P1-6：GPIOA(PA1红LED) + GPIOB(PB0蜂鸣器, PB1绿LED)]
    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_GPIOB_CLK_ENABLE();
    GPIO_InitTypeDef gpio = {0};
    gpio.Mode  = GPIO_MODE_OUTPUT_PP;
    gpio.Pull  = GPIO_NOPULL;
    gpio.Speed = GPIO_SPEED_FREQ_LOW;

    /* PA1: 红色LED */
    gpio.Pin = LED_RED_PIN;
    HAL_GPIO_Init(GPIOA, &gpio);
    /* PB0+PB1: 蜂鸣器 + 绿色LED */
    gpio.Pin = BUZZER_PIN | LED_GREEN_PIN;
    HAL_GPIO_Init(GPIOB, &gpio);

    // 初始状态：绿灯亮，红灯灭，蜂鸣器关
    // Audit Fix: [P0-2] 蜂鸣器初始状态改为GPIO_PIN_SET(HIGH=OFF)，与低有效硬件匹配
    HAL_GPIO_WritePin(LED_GREEN_PORT, LED_GREEN_PIN, GPIO_PIN_SET);
    HAL_GPIO_WritePin(LED_RED_PORT,   LED_RED_PIN,   GPIO_PIN_RESET);
    HAL_GPIO_WritePin(BUZZER_PORT,    BUZZER_PIN,     GPIO_PIN_SET);

    // 启动 UART 接收中断
    uint8_t dummy;
    HAL_UART_Receive_IT(&huart1, &dummy, 1);
}

/* ---- 主循环（空闲，全部由中断驱动） ---- */
int main(void) {
    HAL_Init();
    SystemClock_Config();          // CubeMX 生成
    MX_GPIO_Init();                // CubeMX 生成
    MX_USART1_UART_Init();         // CubeMX 生成（115200/8N1）
    MX_TIM4_Init();                /* CubeMX 生成（TIM4 PWM 50Hz）[修复N-P1-6] */
    Peripheral_Init();

    while (1) {
        // 全部工作由 UART 接收中断完成，主循环空闲
        HAL_Delay(100);
    }
}
