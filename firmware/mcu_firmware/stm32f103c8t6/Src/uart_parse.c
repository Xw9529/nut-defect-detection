/* uart_parse.c — 串口协议解析 (StdPeriph Library V3.5.0)
 * 【协议设计原理】:
 *   帧格式: CMD:ARGS:CS\n
 *   CS = XOR校验和 (命令行逐字节异或, 2位十六进制小写)
 *
 * 【ISR安全设计 (P0-01)】:
 *   USART RXNE中断: 接收字节→行缓冲 + 标志位置位
 *   主循环调用UART_ProcessLine(): 校验 + 解析 + 发送
 */
#include "main.h"
#include "uart_parse.h"
#include "servo.h"
#include "led_buzzer.h"
#include "sensor.h"
#include "light.h"
#include "error_codes.h"
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <stdlib.h>

/* ---- 共享缓冲区(ISR写入标志, 主循环消费) ---- */
volatile uint8_t  rx_buf[RX_BUF_SIZE];
volatile uint8_t  g_cmd_line_ready = 0;
static char       g_cmd_line[128];

volatile uint32_t g_cs_fail_count = 0;
volatile uint8_t  g_uart_error_flag = 0;
volatile uint8_t  g_line_overflow_flag = 0;

/* [急停协议] 急停状态标志: 0=正常, 1=急停触发
 *   可由GPIO中断(TEST:SENSOR?中PA5)或上位机指令设置
 *   当前默认读取PA5引脚状态(低电平=急停触发, 高电平=正常) */
volatile uint8_t  g_emergency_stop_active = 0;

/* [优化] DMA发送 */
#ifdef USE_UART_DMA
volatile uint8_t g_dma_tx_busy = 0;
static char g_dma_tx_buf[128];
#endif

/* ---- 本地行缓冲(仅ISR访问) ---- */
static uint16_t s_rx_buf_idx = 0;

// [CRITICAL-8 Fix] 接收超时监控: 记录最后收到字节的tick, 200ms无数据→清空缓冲区
static volatile uint32_t s_last_rx_tick = 0;

// [CRITICAL-8 Fix] 连续CS校验失败计数: ≥3次→清空缓冲区+链路重置
static volatile uint8_t  s_consecutive_cs_fails = 0;

/* ================================================================
   StdPeriph USART1中断处理 (替代 HAL_UARTEx_ReceiveToIdle_IT + HAL_UART_IRQHandler)
   在 stm32f1xx_it.c 中 USART1_IRQHandler → UART1_IRQ_Handler()
   RXNE: 逐字节接收 → rx_buf
   IDLE: 帧结束 → 将rx_buf中的字节消费到行缓冲区
   错误: ORE/FE/NE → 置错误标志
   ================================================================ */
static char  s_line_buf[128];
static uint16_t s_line_buf_head = 0;

void UART1_IRQ_Handler(void) {
    /* ---- RXNE: 字节接收 ---- */
    if (USART_GetITStatus(USART1, USART_IT_RXNE) != RESET) {
        uint8_t ch = (uint8_t)USART_ReceiveData(USART1);
        s_last_rx_tick = GetTick();  // [CRITICAL-8 Fix] 记录最后接收时间

        /* 存入 rx_buf (保持接口兼容) */
        if (s_rx_buf_idx < RX_BUF_SIZE) {
            rx_buf[s_rx_buf_idx++] = ch;
        }

        /* 行缓冲: 接收字符直到 \n 或 \r */
        if (ch == '\n' || ch == '\r') {
            if (s_line_buf_head > 0) {
                s_line_buf[s_line_buf_head] = '\0';
                __disable_irq();
                memcpy(g_cmd_line, s_line_buf, s_line_buf_head + 1);
                g_cmd_line_ready = 1;
                __enable_irq();
                s_line_buf_head = 0;
            }
        } else if (s_line_buf_head < (int)sizeof(s_line_buf) - 1) {
            s_line_buf[s_line_buf_head++] = (char)ch;
        } else {
            /* 行缓冲区溢出 */
            s_line_buf_head = 0;
            g_line_overflow_flag = 1;
        }
    }

    /* ---- IDLE: 帧接收完成 (线路空闲) ---- */
    if (USART_GetITStatus(USART1, USART_IT_IDLE) != RESET) {
        /* 读SR再读DR清除IDLE标志 (STM32F10x标准做法) */
        volatile uint32_t tmp = USART1->SR;
        tmp = USART1->DR;
        (void)tmp;
        /* 行缓冲区中若有未完成的行(无换行符的末尾行), 也提交 */
        if (s_line_buf_head > 0) {
            s_line_buf[s_line_buf_head] = '\0';
            __disable_irq();
            memcpy(g_cmd_line, s_line_buf, s_line_buf_head + 1);
            g_cmd_line_ready = 1;
            __enable_irq();
            s_line_buf_head = 0;
        }
    }

    /* ---- 错误处理: ORE(溢出)/FE(帧错误)/NE(噪声) ---- */
    if (USART_GetFlagStatus(USART1, USART_FLAG_ORE) != RESET ||
        USART_GetFlagStatus(USART1, USART_FLAG_FE) != RESET ||
        USART_GetFlagStatus(USART1, USART_FLAG_NE) != RESET) {
        /* 读SR再读DR清除错误标志 */
        volatile uint32_t tmp = USART1->SR;
        tmp = USART1->DR;
        (void)tmp;
#ifdef USE_UART_DMA
        DMA_Cmd(DMA1_Channel4, DISABLE);
        g_dma_tx_busy = 0;
#endif
        g_uart_error_flag = 1;
        s_rx_buf_idx = 0;
        s_line_buf_head = 0;
    }
}

/* 重新启动 USART1 RX 中断接收 */
void UART_StartRxIT(void) {
    s_rx_buf_idx = 0;
    s_line_buf_head = 0;
    /* 确保 USART1 已使能, RXNE+IDLE 中断已开启 */
    USART_Cmd(USART1, ENABLE);
    USART_ITConfig(USART1, USART_IT_RXNE, ENABLE);
    USART_ITConfig(USART1, USART_IT_IDLE, ENABLE);
}

/* ---- XOR 校验和 ---- */
static uint8_t calc_xor_checksum(const char* s, int len) {
    uint8_t cs = 0;
    for (int i = 0; i < len; i++) cs ^= (uint8_t)s[i];
    return cs;
}

static const char* find_last_colon(const char* s, int max_len) {
    const char* found = NULL;
    for (int i = 0; i < max_len && s[i] != '\0'; i++) {
        if (s[i] == ':') found = s + i;
    }
    return found;
}

static int validate_and_strip_checksum(char* line_buf) {
    int total_len = (int)strlen(line_buf);
    if (total_len < 3) return total_len;

    const char* last_colon = find_last_colon(line_buf, total_len);
    if (!last_colon) return total_len;

    int cmd_len = (int)(last_colon - line_buf);
    const char* cs_str = last_colon + 1;

    if (strlen(cs_str) != 2) return total_len;

    char cs_hex[3] = {cs_str[0], cs_str[1], '\0'};
    char* endptr = NULL;
    unsigned long expected_cs = strtoul(cs_hex, &endptr, 16);
    if (endptr != cs_hex + 2) return total_len;

    uint8_t actual_cs = calc_xor_checksum(line_buf, cmd_len);
    if ((uint8_t)expected_cs != actual_cs) {
        /* 【Fix CS-DIAG】校验和失败时输出诊断信息:
         *   原始帧(含CS)、预期CS、实际CS，方便对比RK3588端发送内容 */
        log_printf("WARN", "UART", ERR_SERIAL_CS_FAIL,
                   "raw=[%s] exp=0x%02lX act=0x%02X",
                   line_buf, expected_cs, actual_cs);
        // [CRITICAL-8 Fix] 连续CS失败计数: ≥3次→清空缓冲区+重置
        s_consecutive_cs_fails++;
        if (s_consecutive_cs_fails >= 3) {
            s_rx_buf_idx = 0;
            s_line_buf_head = 0;
            s_consecutive_cs_fails = 0;
            log_printf("ERROR", "UART", ERR_SERIAL_RESET,
                       "连续3次CS失败, 已清空接收缓冲区");
        }
        return -1;
    }
    s_consecutive_cs_fails = 0;  // [CRITICAL-8 Fix] CS成功→清零

    line_buf[cmd_len] = '\0';
    return cmd_len;
}

/* ---- 前向声明: 串口响应函数(定义见文件末尾) ---- */
static void uart_tx_response(const char* prefix, const char* fmt, ...);

/* ---- 主循环调用: 消费完整命令行 ---- */
void UART_ProcessLine(void) {
    if (!g_cmd_line_ready) return;

    __disable_irq();
    char line[128];
    memcpy(line, g_cmd_line, sizeof(line));
    g_cmd_line_ready = 0;
    __enable_irq();

    int len = validate_and_strip_checksum(line);
    if (len >= 0) {
        ParseCommand(line);
    } else {
        g_cs_fail_count++;
        uart_tx_response("NAK", "CS_FAIL:%lu", g_cs_fail_count);
        if (g_cs_fail_count > 0 && (g_cs_fail_count % 100) == 0) {
            MX_USART1_UART_Init();
            UART_StartRxIT();
            g_cs_fail_count = 0;
        }
    }
}

/* ================================================================
   串口发送响应 (双路径: DMA异步 / 阻塞同步)
   ================================================================ */
static void uart_tx_response(const char* prefix, const char* fmt, ...) {
    char buf[128];
    /* 【Fix CS-PROTO】前缀与负载间添加 ':' 分隔符，确保 RK3588 端
     *   startsWith("ACK:") / startsWith("NAK:") 精确匹配。
     *   旧格式: "ACKSERVO:90" → startsWith("ACK:")=false → 响应被丢弃
     *   新格式: "ACK:SERVO:90" → startsWith("ACK:")=true  → 正常解析 */
    int len = snprintf(buf, sizeof(buf), "%s:", prefix);
    va_list ap;
    va_start(ap, fmt);
    len += vsnprintf(buf + len, sizeof(buf) - len, fmt, ap);
    va_end(ap);

    if (len >= (int)sizeof(buf) - 4) {
        strcpy(buf, "NAK:TX_OVERFLOW:00\n");
        len = (int)strlen(buf);
    } else {
        uint8_t cs = 0;
        for (int i = 0; i < len; i++) cs ^= (uint8_t)buf[i];
        len += snprintf(buf + len, sizeof(buf) - len, ":%02x\n", cs);
    }

#ifdef USE_UART_DMA
    /* DMA异步发送 */
    uint32_t wait_start = GetTick();
    while (g_dma_tx_busy) {
        if ((uint32_t)(GetTick() - wait_start) > 100) {
            DMA_Cmd(DMA1_Channel4, DISABLE);
            g_dma_tx_busy = 0;
            break;
        }
        IWDG_ReloadCounter();
    }

    len = (len < (int)sizeof(g_dma_tx_buf)) ? len : (int)sizeof(g_dma_tx_buf) - 1;
    memcpy(g_dma_tx_buf, buf, len);
    g_dma_tx_busy = 1;

    /* 配置DMA传输 */
    DMA_Cmd(DMA1_Channel4, DISABLE);
    DMA_SetCurrDataCounter(DMA1_Channel4, len);
    DMA1_Channel4->CMAR = (uint32_t)g_dma_tx_buf;
    USART_DMACmd(USART1, USART_DMAReq_Tx, ENABLE);
    DMA_Cmd(DMA1_Channel4, ENABLE);
#else
    /* 阻塞发送 */
    for (int i = 0; i < len; i++) {
        while (USART_GetFlagStatus(USART1, USART_FLAG_TXE) == RESET);
        USART_SendData(USART1, (uint8_t)buf[i]);
    }
    while (USART_GetFlagStatus(USART1, USART_FLAG_TC) == RESET);
#endif
}

/* ---- 【P0-03修复】精确命令匹配 ---- */
/* Audit Fix: [P1-5] 增加终止符检查: s[plen]非'\0'或':'时拒绝匹配，
 *   防止"LED:1:ONABC"等尾部垃圾字符被误匹配为"LED:1:ON"。 */
static inline int cmd_match(const char* s, const char* pattern) {
    int plen = (int)strlen(pattern);
    if (strncmp(s, pattern, plen) != 0) return 0;
    // Audit Fix: [P1-5] 验证匹配结束位置是字符串结尾或冒号分隔符，拒绝尾部垃圾字符
    if (s[plen] != '\0' && s[plen] != ':') return 0;
    int s_colons = 0, p_colons = 0;
    for (int i = 0; s[i]; i++) if (s[i] == ':') s_colons++;
    for (int i = 0; pattern[i]; i++) if (pattern[i] == ':') p_colons++;
    return (s_colons == p_colons) ? 1 : 0;
}

void ParseCommand(const char *s) {
    /* ---- 原有指令 ---- */
    /* 【Fix ACK-01】LED指令补全ACK回包, 与上位机协议对齐 */
    if (cmd_match(s, "LED:1:ON"))        { LED_Red_On();
        uart_tx_response("ACK", "LED:1:ON"); }
    else if (cmd_match(s, "LED:1:OFF"))  { LED_Red_Off();
        uart_tx_response("ACK", "LED:1:OFF"); }
    else if (cmd_match(s, "LED:2:ON"))   { LED_Green_On();
        uart_tx_response("ACK", "LED:2:ON"); }
    else if (cmd_match(s, "LED:2:OFF"))  { LED_Green_Off();
        uart_tx_response("ACK", "LED:2:OFF"); }

    /* [Fault2-Fix] SERVO指令: 按总冒号数区分新旧格式
     *   SERVO:2:45 → 2个冒号=新格式: level=2(严重)→Servo1(PB6), ang=45
     *   SERVO:1:135→ 2个冒号=新格式: level=1(一般)→Servo2(PB7), ang=135
     *   SERVO:90   → 1个冒号=旧格式: 双舵机同步同角度(兼容)
     * Audit Fix: [C-3] LEVEL=缺陷等级(非通道号). 上位机rejectByLevel()据此映射:
     *   level=2→SERVO:2→Servo1(PB6)NG箱, level=1→SERVO:1→Servo2(PB7)次品箱.
     *   此映射不可单方面修改,需与上位机serial_peripheral_ctrl.cpp保持严格一致. */
    else if (strncmp(s, "SERVO:", 6) == 0) {
        int colon_cnt = 0;
        for (const char* p = s; *p; p++) if (*p == ':') colon_cnt++;

        if (colon_cnt >= 2) {
            /* 新格式: SERVO:LEVEL:angle */
            const char* seg = s + 6;                 /* "2:45" */
            const char* col = strchr(seg, ':');      /* ":45"  */
            if (col) {
                int level = atoi(seg);               /* "2"→2 */
                uint8_t ang = (uint8_t)atoi(col + 1);/* "45"→45 */
                if (ang > 180) ang = 180;
                if (level == 2) {
                    Servo_SetAngle1(ang);  /* 严重→Servo1(PB6) NG箱 */
                    uart_tx_response("ACK", "SERVO:1:%d", ang);
                } else {
                    Servo_SetAngle2(ang);  /* 一般→Servo2(PB7) 次品箱 */
                    uart_tx_response("ACK", "SERVO:2:%d", ang);
                }
            }
        } else {
            /* 旧格式: SERVO:angle (双舵机同步) */
            uint8_t ang = (uint8_t)atoi(s + 6);
            if (ang > 180) ang = 180;
            Servo_SetAngle(ang);
            uart_tx_response("ACK", "SERVO:%d", ang);
        }
    }

    /* BUZZER */
    else if (cmd_match(s, "BUZZER:ON"))  { Buzzer_On();
        uart_tx_response("ACK", "BUZZER:ON"); }
    else if (cmd_match(s, "BUZZER:OFF")) { Buzzer_Off();
        uart_tx_response("ACK", "BUZZER:OFF"); }
    else if (strncmp(s, "BUZZER:PATTERN:", 15) == 0) {
        int lvl = atoi(s + 15);
        if (lvl < 0) lvl = 0; if (lvl > 2) lvl = 2;
        Buzzer_StartPattern((BuzzerPattern)lvl);
        LightAlarm_SetMode((LightAlarmMode)lvl);
        uart_tx_response("ACK", "BUZZER:PATTERN:%d", lvl);
    }
    /* LIGHT:ALARM:OFF */
    else if (cmd_match(s, "LIGHT:ALARM:OFF")) {
        LightAlarm_Stop();
        Buzzer_StopPattern();
        uart_tx_response("ACK", "ALARM:OFF");
    }
    /* LIGHT:ALARM:MODE:<0~3> */
    else if (strncmp(s, "LIGHT:ALARM:", 12) == 0) {
        int mode = atoi(s + 12);
        if (mode < 0) mode = 0; if (mode > 3) mode = 3;
        LightAlarm_SetMode((LightAlarmMode)mode);
        uart_tx_response("ACK", "LIGHT:ALARM:%d", mode);
    }

    /* ---- 灯带控制 ---- */
    else if (strncmp(s, "LIGHT:SET:", 10) == 0) {
        Light_SetManual(atoi(s + 10));
        uart_tx_response("ACK", "LIGHT:SET");
    }
    else if (cmd_match(s, "LIGHT:AUTO")) {
        Light_SetAuto();
        uart_tx_response("ACK", "LIGHT:AUTO");
    }
    else if (cmd_match(s, "LIGHT:OFF"))  {
        Light_Off();
        uart_tx_response("ACK", "LIGHT:OFF");
    }

    /* ---- 传感器查询 ---- */
    else if (cmd_match(s, "SENSOR:GET")) {
        int mode = Light_IsAuto() ? 1 : 0;
        uart_tx_response("SENSOR", "%.1f:%d:%lu:%d",
            Light_GetLux(), (int)g_last_lux_bright,
            Sensor_GetSlotCount(), mode);
    }
    else if (cmd_match(s, "SLOT:RESET")) {
        Sensor_ClearSlotCount();
        uart_tx_response("ACK", "SLOT:RESET");
    }
    /* ---- 剔除锁定复位: REJECT:RESET ---- */
    /*   [Fix C-4] 上位机resetRejectLock()发送此指令，MCU复位剔除锁定状态 */
    else if (cmd_match(s, "REJECT:RESET")) {
        LedBuzzer_ResetRejectLock();
        uart_tx_response("ACK", "REJECT:RESET");
    }

    /* ---- MOSFET灯带控制 ---- */
    else if (strncmp(s, "MOS:1:", 6) == 0) {
        int pct = atoi(s + 6);
        if (pct < 0 || pct > 100) {
            uart_tx_response("NAK", "MOS:INVALID_PCT:%d", pct);
        } else {
            MOSFET_SetPWM(pct);
            uart_tx_response("ACK", "MOS:1:%d", pct);
        }
    }
    else if (strncmp(s, "MOS:2:", 6) == 0) {
        int pct = atoi(s + 6);
        if (pct < 0 || pct > 100) {
            uart_tx_response("NAK", "MOS:INVALID_PCT:%d", pct);
        } else {
            MOSFET_SetPWM(pct);
            uart_tx_response("ACK", "MOS:2:%d", pct);
        }
    }
    else if (cmd_match(s, "MOS:3:ON"))   { uart_tx_response("NAK", "MOS:CH3_DEPRECATED"); }
    else if (cmd_match(s, "MOS:3:OFF"))  { uart_tx_response("NAK", "MOS:CH3_DEPRECATED"); }
    else if (cmd_match(s, "MOS:4:ON"))   { uart_tx_response("NAK", "MOS:CH4_DEPRECATED"); }
    else if (cmd_match(s, "MOS:4:OFF"))  { uart_tx_response("NAK", "MOS:CH4_DEPRECATED"); }
    else if (cmd_match(s, "MOS:ALL:OFF")){ MOSFET_Off();
        uart_tx_response("ACK", "MOS:ALL:OFF"); }

    /* ---- 【Fix HB-01】心跳查询: RK3588发送ALIVE:? → STM32回ALIVE:OK+固件信息 ---- */
    else if (cmd_match(s, "ALIVE:?")) {
        /* [白盒验证] 增强心跳: 返回固件版本+编译时间+运行时长+外设状态 */
        uint32_t uptime_s = GetTick() / 1000;
        uart_tx_response("ALIVE", "OK:FW=%s:BUILD=%s %s:UPTIME=%lus:I2C=%s:SENSOR=%s",
            "v2.1-stm32", __DATE__, __TIME__, uptime_s,
            Light_IsDeviceOk() ? "OK" : "FAULT",
            (Sensor_SelfTest() >= 1) ? "OK" : "FAULT");
    }

    /* ---- [急停协议] EMERGENCY:STATUS — 查询急停状态, 与RK3588端isEmergencyStopActive()配对 ---- */
    /*   返回格式: EMERGENCY:STATUS:0:CS (0=正常) 或 EMERGENCY:STATUS:1:CS (1=急停触发) */
    /*   急停状态来源于PA5引脚(低电平=急停触发) + 软件标志位g_emergency_stop_active */
    else if (cmd_match(s, "EMERGENCY:STATUS")) {
        /* 读取PA5引脚状态: 高电平=正常, 低电平=急停触发 */
        uint8_t pa5 = (GPIO_ReadInputDataBit(GPIOA, GPIO_Pin_5) == Bit_SET) ? 1 : 0;
        uint8_t estop = (pa5 == 0) ? 1 : g_emergency_stop_active;  /* 硬件优先, 软件兜底 */
        g_emergency_stop_active = estop;  /* 同步更新软件标志 */
        uart_tx_response("EMERGENCY", "STATUS:%d", estop);
    }
    /* [急停协议] EMERGENCY:CLEAR — 清除软件急停标志（硬件急停需物理释放PA5） */
    else if (cmd_match(s, "EMERGENCY:CLEAR")) {
        g_emergency_stop_active = 0;
        uart_tx_response("ACK", "EMERGENCY:CLEAR");
    }

    /* ================================================================
       [白盒验证] TEST: 前缀调试指令集 — 与业务指令完全隔离，不影响正常运行
       用途: 无需启动RK端完整程序，用串口工具逐项验证外设
       格式: TEST:<外设>:<参数>  或  SELFTEST (全外设自检)
       ================================================================ */
    /* TEST:SERVO:1:90 → 1号舵机转到90度 */
    else if (strncmp(s, "TEST:SERVO:", 11) == 0) {
        const char* seg = s + 11;        /* "1:90" */
        const char* col = strchr(seg, ':');
        if (!col) {
            uart_tx_response("NAK", "TEST:SERVO:FORMAT:ERR:expect_CH:ANGLE");
        } else {
            int ch = atoi(seg);
            uint8_t ang = (uint8_t)atoi(col + 1);
            if (ch < 1 || ch > 2) {
                uart_tx_response("NAK", "TEST:SERVO:CHANNEL_OUT_OF_RANGE:%d", ch);
            } else if (ang > 180) {
                uart_tx_response("NAK", "TEST:SERVO:ANGLE_OUT_OF_RANGE:%d", ang);
            } else {
                if (ch == 1) Servo_SetAngle1(ang);
                else         Servo_SetAngle2(ang);
                uart_tx_response("ACK", "SERVO:%d:%d:OK", ch, ang);
            }
        }
    }
    /* TEST:BUZZER:1000 → 蜂鸣器响1000ms */
    else if (strncmp(s, "TEST:BUZZER:", 12) == 0) {
        int dur = atoi(s + 12);
        if (dur < 0 || dur > 10000) {
            uart_tx_response("NAK", "TEST:BUZZER:DURATION_OUT_OF_RANGE:%d", dur);
        } else {
            Buzzer_On();
            Delay_ms((uint32_t)dur);
            Buzzer_Off();
            uart_tx_response("ACK", "BUZZER:%d:OK", dur);
        }
    }
    /* TEST:LED:RED:1 → 红灯亮, TEST:LED:GREEN:0 → 绿灯灭 */
    else if (strncmp(s, "TEST:LED:", 9) == 0) {
        const char* color = s + 9;
        if (strncmp(color, "RED:", 4) == 0) {
            int on = atoi(color + 4);
            if (on) LED_Red_On(); else LED_Red_Off();
            uart_tx_response("ACK", "LED:RED:%d:OK", on);
        } else if (strncmp(color, "GREEN:", 6) == 0) {
            int on = atoi(color + 6);
            if (on) LED_Green_On(); else LED_Green_Off();
            uart_tx_response("ACK", "LED:GREEN:%d:OK", on);
        } else {
            uart_tx_response("NAK", "TEST:LED:UNKNOWN_COLOR");
        }
    }
    /* TEST:SENSOR? → 查询光电传感器当前状态 */
    else if (cmd_match(s, "TEST:SENSOR?")) {
        uint8_t pa0 = (GPIO_ReadInputDataBit(GPIOA, GPIO_Pin_0) == Bit_SET) ? 1 : 0;
        uint8_t pa4 = (GPIO_ReadInputDataBit(GPIOA, GPIO_Pin_4) == Bit_SET) ? 1 : 0;
        uart_tx_response("SENSOR", "%s:%s",
            pa0 ? "IDLE" : "DETECTED",   /* TCRT5000: PA0高=空闲, 低=检测到工件 */
            pa4 ? "IDLE" : "BLOCKED");    /* 槽型:     PA4高=空闲, 低=过料遮挡 */
    }
    /* TEST:LIGHT:80 → 光源亮度调到80% */
    else if (strncmp(s, "TEST:LIGHT:", 11) == 0) {
        int pct = atoi(s + 11);
        if (pct < 0 || pct > 100) {
            uart_tx_response("NAK", "TEST:LIGHT:PCT_OUT_OF_RANGE:%d", pct);
        } else {
            Light_SetManual(pct);
            uart_tx_response("ACK", "LIGHT:%d:OK", pct);
        }
    }
    /* TEST:WORKPIECE:LED → 模拟工件到位LED联动演示 */
    else if (cmd_match(s, "TEST:WORKPIECE:LED")) {
        LED_Green_Off(); LED_Red_On();  Delay_ms(500);
        LED_Red_Off();   LED_Green_On(); Delay_ms(300);
        uart_tx_response("ACK", "WORKPIECE:LED:OK");
    }
    /* TEST:I2C? → 查询BH1750状态 */
    else if (cmd_match(s, "TEST:I2C?")) {
        int ok = Light_IsDeviceOk();
        float lux = Light_GetLux();
        uart_tx_response("TEST", "I2C:%s:LUX:%.1f",
            ok ? "OK" : "FAULT", lux);
    }

    /* ---- 增强版自检(含编译信息): SELFTEST (扩展版) ---- */
    /*   原有 SELFTEST 仅做硬件自检, 此处新增完整版输出编译时间+固件版本 */
    /*   修复P0-1：将SELFTEST自检逻辑包裹在cmd_match条件分支中，防止每条命令都触发舵机/蜂鸣器异常动作 */
    else if (cmd_match(s, "SELFTEST")) {
        if (!Light_IsDeviceOk()) {
            uart_tx_response("SELFTEST", "ERR:BH1750");
            return;
        }

        int sensor_status = Sensor_SelfTest();
        if (sensor_status == 0) {
            uart_tx_response("SELFTEST", "ERR:SENSOR");
            return;
        }

        int light_ok  = Light_SelfTest();
        int servo_ok  = Servo_SelfTest();
        int buzzer_ok = Buzzer_SelfTest();

        int total = 1  /* BH1750已通过 */
                  + (sensor_status >= 1 ? 1 : 0)
                  + (light_ok  ? 1 : 0)
                  + (servo_ok  ? 1 : 0)
                  + (buzzer_ok ? 1 : 0);
        int max_total = 5;

        if (sensor_status == 1) {
            uart_tx_response("SELFTEST", "OK:%d/%d:BUSY_SENSOR", total, max_total);
        } else if (total >= 4) {
            uart_tx_response("SELFTEST", "OK:%d/%d", total, max_total);
        } else {
            char err_detail[32] = {0};
            int off = 0;
            if (!light_ok)  off += snprintf(err_detail + off, sizeof(err_detail) - off, "LIGHT ");
            if (!servo_ok)  off += snprintf(err_detail + off, sizeof(err_detail) - off, "SERVO ");
            if (!buzzer_ok) off += snprintf(err_detail + off, sizeof(err_detail) - off, "BUZZER");
            for (int i = off - 1; i >= 0 && err_detail[i] == ' '; i--) err_detail[i] = '\0';
            uart_tx_response("SELFTEST", "ERR:%d/%d:%s", total, max_total, err_detail);
        }
    }
    // Audit Fix: [P2-8] 无法识别的命令发送NAK响应，替代原静默丢弃
    else {
        uart_tx_response("NAK", "UNKNOWN_CMD");
    }
}

/* ---- 【Fix HB-01】心跳上报: 主循环1秒调用一次 ---- */
void UART_SendHeartbeat(void) {
    uart_tx_response("ALIVE", "1");
}

/* ---- [CRITICAL-8 Fix] 接收超时检查: 主循环每100ms调用一次 ---- */
/*    若超过200ms未收到任何字节, 清空接收缓冲区与解析状态 */
void UART_CheckRxTimeout(void) {
    if (s_line_buf_head > 0) {
        uint32_t elapsed = GetTick() - s_last_rx_tick;
        if (elapsed > 200) {
            /* 接收中途超时200ms → 清空半帧数据, 等待新帧开始 */
            s_rx_buf_idx = 0;
            s_line_buf_head = 0;
            s_consecutive_cs_fails = 0;
        }
    }
}

/* ---- 主循环调用: 工件到位主动上报 ---- */
void UART_WorkpieceCheck(void) {
    if (Sensor_ConsumeWorkpieceFlag()) {
        uart_tx_response("WORKPIECE", "READY");
    }
}
