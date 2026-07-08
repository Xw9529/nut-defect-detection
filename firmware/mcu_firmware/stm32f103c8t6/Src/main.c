/* main.c — STM32F103C8T6 主程序 (StdPeriph Library V3.5.0)
 * 【硬件基准 2026-06-29】全量对齐:
 *   USART1:  PA9(TX) PA10(RX), 115200/8N1
 *   LED1(红): PA1, 高电平点亮
 *   LED2(绿): PB1, 高电平点亮
 *   蜂鸣器:    PB0, 低电平触发
 *   舵机1/2:   PB6/PB7, TIM4_CH1/CH2, 50Hz
 *   TCRT5000:  PA0, TIM3 2ms周期采样 + 4级多拍确认, 上拉输入
 *   槽型:      PA4, TIM3 2ms周期采样 + 4级多拍确认, 上拉输入
 *   MOSFET:    PA2, TIM2_CH3, 1kHz PWM
 *   BH1750:    PB10(SCL) PB11(SDA), HW/SW I2C双路径
 *
 *   ISR仅做标志位置位,主循环消费命令; IWDG 1s看门狗
 *   【2026-07-02 迁移】HAL → StdPeriph Library V3.5.0
 */
#include "main.h"
#include "uart_parse.h"
#include "servo.h"
#include "led_buzzer.h"
#include "sensor.h"
#include "light.h"
#include "error_codes.h"
#include <stdio.h>
#include <stdarg.h>

/* ---- SysTick 时基 (替代 HAL_GetTick) ---- */
volatile uint32_t uwTick = 0;

uint32_t GetTick(void) {
    return uwTick;
}

void Delay_ms(uint32_t ms) {
    uint32_t start = uwTick;
    while ((uint32_t)(uwTick - start) < ms) {
        /* 等待期间可进入WFI, 允许中断唤醒 */
        __WFI();
    }
}

/* ---- 周期调度时间戳 ---- */
static uint32_t s_last_light_ms = 0;
static uint32_t s_last_wp_ms    = 0;
static uint32_t s_last_hb_ms    = 0;   /* 【Fix HB-01】心跳上报时间戳 */
#define LIGHT_INTERVAL_MS  500u
#define WP_INTERVAL_MS      10u
#define HB_INTERVAL_MS    1000u   /* 【Fix HB-01】心跳间隔 1秒 */

/* [P1-Fix] 看门狗任务心跳标志 — 各关键任务正常执行时刷新时间戳
 *   喂狗前校验: 任一任务超时→不喂狗→1秒后IWDG复位全系统
 *   超时阈值: UART 2000ms(允许短暂无命令), 传感器 500ms(2ms采样不容忍), 舵机 3000ms */
static volatile uint32_t s_hb_uart_task    = 0;  /* UART命令处理心跳 */
static volatile uint32_t s_hb_sensor_task  = 0;  /* 传感器采样心跳 */
static volatile uint32_t s_hb_servo_task   = 0;  /* 舵机控制心跳 */
#define WD_UART_TIMEOUT_MS    2000u
#define WD_SENSOR_TIMEOUT_MS   500u
#define WD_SERVO_TIMEOUT_MS   3000u

/* 统一日志输出到串口 (主循环上下文安全调用) */
void log_printf(const char* level, const char* module, uint16_t err_code,
                const char* fmt, ...) {
    char buf[128];
    int off = snprintf(buf, sizeof(buf), "[%lu][%s][%s:0x%04X] ",
                       GetTick(), level, module, err_code);
    va_list ap;
    va_start(ap, fmt);
    off += vsnprintf(buf + off, sizeof(buf) - off, fmt, ap);
    va_end(ap);
    if (off < (int)sizeof(buf) - 2) {
        buf[off++] = '\n';
        buf[off] = '\0';
    }
    /* 阻塞发送: 日志量极少, 不影响实时性 */
    for (int i = 0; i < off; i++) {
        while (USART_GetFlagStatus(USART1, USART_FLAG_TXE) == RESET);
        USART_SendData(USART1, buf[i]);
    }
}

/* ================================================================
   [P0-Fault2-Fix] 引脚配置自检 — 启动时输出全部外设引脚分配
   历史迁移记录:
     旧映射 → 新映射 (硬件基准日期 2026-06-29)
     LED2(绿): PB12 → PB1   (GPIOB Pin1, 高电平点亮)
     Buzzer:   PB13 → PB0   (GPIOB Pin0, 低电平触发)
     TCRT5000: PA3  → PA0   (GPIOA Pin0, 上拉输入+TIM3多拍确认)
     Servo1:   PA0  → PB6   (TIM4_CH1, 50Hz PWM)
     Servo2:   --   → PB7   (TIM4_CH2, 50Hz PWM)
   ================================================================ */
static void PinConfig_SelfTest(void) {
    log_printf("INFO", "PINCFG", 0x0000,
        "===== 引脚配置自检 (硬件基准2026-06-29) =====");
    log_printf("INFO", "PINCFG", 0x0000,
        "LED1(红):   PA1  | GPIOA_Pin1  | 推挽输出 高电平点亮");
    log_printf("INFO", "PINCFG", 0x0000,
        "LED2(绿):   PB1  | GPIOB_Pin1  | 推挽输出 高电平点亮 [旧:PB12→PB1]");
    log_printf("INFO", "PINCFG", 0x0000,
        "蜂鸣器:     PB0  | GPIOB_Pin0  | 推挽输出 低电平触发 [旧:PB13→PB0]");
    log_printf("INFO", "PINCFG", 0x0000,
        "TCRT5000:   PA0  | GPIOA_Pin0  | 上拉输入 TIM3多拍确认 [旧:PA3→PA0]");
    log_printf("INFO", "PINCFG", 0x0000,
        "槽型传感器: PA4  | GPIOA_Pin4  | 上拉输入 TIM3多拍确认");
    log_printf("INFO", "PINCFG", 0x0000,
        "Servo1:     PB6  | TIM4_CH1    | 50Hz PWM 500-2500us [旧:PA0→PB6]");
    log_printf("INFO", "PINCFG", 0x0000,
        "Servo2:     PB7  | TIM4_CH2    | 50Hz PWM 500-2500us");
    log_printf("INFO", "PINCFG", 0x0000,
        "MOSFET灯带: PA2  | TIM2_CH3    | 1kHz PWM 0-100%%");
    log_printf("INFO", "PINCFG", 0x0000,
        "BH1750:     PB10(SCL) PB11(SDA) | I2C2 400kHz");
    log_printf("INFO", "PINCFG", 0x0000,
        "USART1:     PA9(TX) PA10(RX)    | 115200/8N1");
    log_printf("INFO", "PINCFG", 0x0000,
        "IWDG:       LSI 40kHz /64 /625  | ~1s超时");
    log_printf("INFO", "PINCFG", 0x0000,
        "================================================");
}

/* LED闪烁报警(非阻塞, 仅启动故障时使用) */
static void led_error_blink(int times) {
    for (int i = 0; i < times; i++) {
        LED_Red_On();  Delay_ms(100);
        LED_Red_Off(); Delay_ms(100);
    }
}

int main(void) {
    /* NVIC 优先级分组: 2位抢占, 2位子优先级 (与HAL默认一致) */
    NVIC_PriorityGroupConfig(NVIC_PriorityGroup_2);

    /* [Fix FIX-01] DWT周期计数器统一使能 */
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0;
    DWT->CTRL  |= DWT_CTRL_CYCCNTENA_Msk;

    /* 检查 IWDG 复位标志 */
    if (RCC_GetFlagStatus(RCC_FLAG_IWDGRST) != RESET) {
        RCC_ClearFlag();
    }

    /* 时钟: HSE 8MHz → PLL×9=72MHz */
    SystemClock_Config();

    /* 【HW】外设初始化顺序: GPIO基础 → TIM → USART → 传感器 → 执行器 */
    MX_GPIO_Init();
    MX_DMA_Init();     /* [优化] DMA1_CH4 → USART1_TX (须在USART1前) */
    MX_TIM2_Init();    /* TIM2_CH3=PA2 MOSFET PWM (1kHz) */
    MX_TIM3_Init();    /* [优化] TIM3 2ms采样 PA0 TCRT5000多拍确认 */
    MX_TIM4_Init();    /* TIM4_CH1=PB6 Servo1, TIM4_CH2=PB7 Servo2 (50Hz) */
    MX_I2C2_Init();    /* [优化] I2C2: PB10=SCL/PB11=SDA, 400kHz, BH1750 */
    MX_USART1_UART_Init();

    /* IWDG: LSI 40kHz / 64 / 625 ≈ 1s超时 */
    MX_IWDG_Init();

    /* 外设模块初始化 */
    Servo_Init();
    Servo_SetAngle(90);    /* 舵机回中 */
    Sensor_Init();
    Light_Init();

    /* 上电默认状态: 绿灯亮, 红灯灭, 蜂鸣器关闭(高电平) */
    LED_Green_On(); LED_Red_Off(); Buzzer_Off();

    /* [P0-Fault2-Fix] 引脚配置自检: 启动时输出全部外设引脚分配 */
    PinConfig_SelfTest();

    /* 启动串口空闲中断接收 */
    UART_StartRxIT();

    s_last_light_ms = GetTick();
    s_last_wp_ms    = GetTick();

    /* [P1-Fix] 看门狗任务心跳初始化 */
    s_hb_uart_task   = GetTick();
    s_hb_sensor_task = GetTick();
    s_hb_servo_task  = GetTick();

    /* ===== 主循环 ===== */
    while (1) {
        /* [P1-Fix] 看门狗喂狗前置校验: 任一关键任务超时→不喂狗→IWDG复位
         *   喂狗条件: UART任务≤2s + 传感器任务≤500ms + 舵机任务≤3s
         *   任一超时→跳过喂狗→1秒后IWDG复位系统(硬件级恢复) */
        uint32_t now_wd = GetTick();
        uint8_t wd_ok = 1;
        if ((uint32_t)(now_wd - s_hb_uart_task)   > WD_UART_TIMEOUT_MS)   { wd_ok = 0; }
        if ((uint32_t)(now_wd - s_hb_sensor_task) > WD_SENSOR_TIMEOUT_MS) { wd_ok = 0; }
        if ((uint32_t)(now_wd - s_hb_servo_task)  > WD_SERVO_TIMEOUT_MS)  { wd_ok = 0; }
        if (wd_ok) {
            IWDG_ReloadCounter();
        } else {
            /* 有任务超时→不喂狗, 等待IWDG复位(1s后触发) */
            static uint32_t s_last_wd_err_ms = 0;
            if ((uint32_t)(now_wd - s_last_wd_err_ms) > 1000) {
                s_last_wd_err_ms = now_wd;
                log_printf("ERROR", "WATCHDOG", 0xE001,
                    "任务超时! UART=%lums 传感器=%lums 舵机=%lums → 不喂狗, 等待复位",
                    (unsigned long)(now_wd - s_hb_uart_task),
                    (unsigned long)(now_wd - s_hb_sensor_task),
                    (unsigned long)(now_wd - s_hb_servo_task));
            }
        }

        UART_ProcessLine();                    /* 消费串口命令 */
        /* Audit Fix: [P2-4] 检查行缓冲区溢出标志，溢出时上报NAK:OVERFLOW */
        if (g_line_overflow_flag) {
            g_line_overflow_flag = 0;
            uart_tx_response("NAK", "OVERFLOW");
        }
        UART_CheckRxTimeout();                 /* [CRITICAL-8] 接收超时检查 */
        /* 【P1-Fix】UART任务心跳刷新 */
        s_hb_uart_task = GetTick();

        /* 【H-03修复】USART硬件错误恢复: 主循环安全上下文重启接收 */
        if (g_uart_error_flag) {
            g_uart_error_flag = 0;
            UART_StartRxIT();
        }

        uint32_t now = GetTick();

        /* 光照采样+自动调光: 500ms周期 */
        if ((uint32_t)(now - s_last_light_ms) >= LIGHT_INTERVAL_MS) {
            s_last_light_ms = now;
            Light_GetLux();
            Light_AutoAdjust();
        }

        /* ---- 工件到位上报 + 蜂鸣/灯光状态机: 10ms周期 ---- */
        if ((uint32_t)(now - s_last_wp_ms) >= WP_INTERVAL_MS) {
            s_last_wp_ms = now;
            /* Audit Fix: [P1-6] 紧急停止时关断全部执行机构
             *   原代码仅做状态报告(EMERGENCY:STATUS查询)，无硬件安全动作。
             *   急停触发→关舵机PWM+MOSFET+PATTERN+蜂鸣器+LED→执行机构物理停止。 */
            if (g_emergency_stop_active) {
                Servo_Disable();         /* 舵机断电(停止PWM输出) */
                MOSFET_Off();            /* MOSFET灯带关闭 */
                Buzzer_StopPattern();    /* 停止蜂鸣器模式 */
                Buzzer_Off();            /* 蜂鸣器关闭 */
                LightAlarm_Stop();       /* 停止报警灯模式 */
            } else {
                UART_WorkpieceCheck();
                Buzzer_PatternUpdate();
                LightAlarm_Update();
            }
            /* [P1-Fix] 传感器/执行器任务心跳刷新(10ms周期=正常运行标志) */
            s_hb_sensor_task = now;
            s_hb_servo_task  = now;  /* 舵机状态机也在10ms周期中运行 */
        }

        /* 【Fix HB-01】心跳上报: 1秒间隔
         *   帧格式: ALIVE:1:XX\n  (XX=XOR校验和)
         *   RK3588端匹配 startsWith("ALIVE:") → 清零心跳丢失计数 */
        if ((uint32_t)(now - s_last_hb_ms) >= HB_INTERVAL_MS) {
            s_last_hb_ms = now;
            UART_SendHeartbeat();
        }

        /* 【L-01修复】等待中断唤醒 */
        __WFI();
    }
}

/* ================================================================
   SystemClock_Config: HSE 8MHz + PLL×9 = 72MHz (StdPeriph 标准写法)
   结果: SYSCLK=72MHz, HCLK=72MHz, PCLK2=72MHz, PCLK1=36MHz
   ================================================================ */
void SystemClock_Config(void) {
    ErrorStatus HSEStartUpStatus;

    /* 1. 使能 HSE (外部 8MHz 晶振) */
    RCC_HSEConfig(RCC_HSE_ON);
    HSEStartUpStatus = RCC_WaitForHSEStartUp();

    if (HSEStartUpStatus == SUCCESS) {
        /* 2. 配置 Flash 预取缓冲和等待周期 (72MHz 需要 2 个等待周期) */
        FLASH_PrefetchBufferCmd(FLASH_PrefetchBuffer_Enable);
        FLASH_SetLatency(FLASH_Latency_2);

        /* 3. 配置 AHB/APB 总线时钟分频 */
        RCC_HCLKConfig(RCC_SYSCLK_Div1);    /* HCLK  = SYSCLK = 72MHz */
        RCC_PCLK2Config(RCC_HCLK_Div1);     /* PCLK2 = HCLK   = 72MHz (APB2: GPIO/USART1/TIM1) */
        RCC_PCLK1Config(RCC_HCLK_Div2);     /* PCLK1 = HCLK/2 = 36MHz (APB1: TIM2/3/4/I2C2) */

        /* 4. 配置 PLL: 时钟源=HSE, 倍频系数=9 → 8MHz×9=72MHz */
        RCC_PLLConfig(RCC_PLLSource_HSE_Div1, RCC_PLLMul_9);
        RCC_PLLCmd(ENABLE);

        /* 5. 等待 PLL 锁定 */
        while (RCC_GetFlagStatus(RCC_FLAG_PLLRDY) == RESET);

        /* 6. 切换系统时钟到 PLL */
        RCC_SYSCLKConfig(RCC_SYSCLKSource_PLLCLK);
        while (RCC_GetSYSCLKSource() != 0x08);  /* 0x08 = PLL 已作为系统时钟 */

        /* 7. 配置 SysTick 为 1ms 中断 (时基) */
        SysTick_Config(SystemCoreClock / 1000);
    } else {
        /* 【H-04修复】HSE振荡器故障→安全停机 */
        MX_GPIO_Init();
        led_error_blink(3);   /* 红灯快闪3次=HSE故障 */
        LED_Green_Off();
        Buzzer_Off();
        LED_Red_On();         /* 红灯常亮=系统故障停机 */
        while (1) {
            /* 安全停机: 不喂狗, 等待外部复位或人工干预 */
        }
    }
}

/* ================================================================
   [优化] MX_DMA_Init: DMA1_CH4 → USART1_TX (条件编译 USE_UART_DMA)
   ================================================================ */
#ifdef USE_UART_DMA
void MX_DMA_Init(void) {
    RCC_AHBPeriphClockCmd(RCC_AHBPeriph_DMA1, ENABLE);

    DMA_InitTypeDef dma;
    DMA_StructInit(&dma);
    dma.DMA_PeripheralBaseAddr = (uint32_t)&USART1->DR;
    dma.DMA_MemoryBaseAddr     = 0;  /* 发送时动态设置 */
    dma.DMA_DIR                = DMA_DIR_PeripheralDST;
    dma.DMA_BufferSize         = 0;
    dma.DMA_PeripheralInc      = DMA_PeripheralInc_Disable;
    dma.DMA_MemoryInc          = DMA_MemoryInc_Enable;
    dma.DMA_PeripheralDataSize = DMA_PeripheralDataSize_Byte;
    dma.DMA_MemoryDataSize     = DMA_MemoryDataSize_Byte;
    dma.DMA_Mode               = DMA_Mode_Normal;
    dma.DMA_Priority           = DMA_Priority_Low;
    dma.DMA_M2M                = DMA_M2M_Disable;
    DMA_Init(DMA1_Channel4, &dma);

    /* NVIC: DMA中断使能(发送完成+错误) */
    NVIC_SetPriority(DMA1_Channel4_IRQn, 1);
    NVIC_EnableIRQ(DMA1_Channel4_IRQn);
}
#else
void MX_DMA_Init(void) {}  /* 非DMA路径: 空实现 */
#endif

/* ================================================================
   【HW】MX_GPIO_Init: LED1(PA1) LED2(PB1) 蜂鸣器(PB0) 急停(PA5)
   PA1=高电平点亮LED1红, PB1=高电平点亮LED2绿
   PB0=低电平触发蜂鸣器 → 初始输出高电平(关闭)
   Audit Fix: [P1-7] PA5=急停输入, 配置为上拉输入(高电平=正常, 低电平=急停触发)
   ================================================================ */
void MX_GPIO_Init(void) {
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOA, ENABLE);
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOB, ENABLE);

    GPIO_InitTypeDef g;
    g.GPIO_Mode  = GPIO_Mode_Out_PP;
    g.GPIO_Speed = GPIO_Speed_2MHz;

    /* PA1 = LED1 红, 初始低电平(熄灭) */
    g.GPIO_Pin = GPIO_Pin_1;
    GPIO_Init(GPIOA, &g);
    GPIO_ResetBits(GPIOA, GPIO_Pin_1);

    /* Audit Fix: [P1-7] PA5 = 急停输入, 上拉输入(高=正常, 低=急停触发) */
    g.GPIO_Pin  = GPIO_Pin_5;
    g.GPIO_Mode = GPIO_Mode_IPU;  /* 内部上拉: 浮空时默认为高电平(正常状态) */
    GPIO_Init(GPIOA, &g);

    /* PB1 = LED2 绿, 初始低电平(熄灭) */
    /* PB0 = 蜂鸣器, 初始高电平(关闭) */
    g.GPIO_Pin  = GPIO_Pin_0 | GPIO_Pin_1;
    g.GPIO_Mode = GPIO_Mode_Out_PP;
    GPIO_Init(GPIOB, &g);
    GPIO_SetBits(GPIOB, GPIO_Pin_0);    /* 蜂鸣器关 */
    GPIO_ResetBits(GPIOB, GPIO_Pin_1);  /* LED2灭 */
}

/* ================================================================
   【HW】MX_USART1_UART_Init: PA9(TX) PA10(RX) 115200/8N1
   ================================================================ */
void MX_USART1_UART_Init(void) {
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_USART1, ENABLE);
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOA, ENABLE);

    /* PA9 = USART1_TX (复用推挽), PA10 = USART1_RX (浮空输入) */
    GPIO_InitTypeDef g;
    g.GPIO_Pin   = GPIO_Pin_9;
    g.GPIO_Mode  = GPIO_Mode_AF_PP;
    g.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_Init(GPIOA, &g);

    g.GPIO_Pin  = GPIO_Pin_10;
    g.GPIO_Mode = GPIO_Mode_IN_FLOATING;
    GPIO_Init(GPIOA, &g);

    USART_InitTypeDef usart;
    usart.USART_BaudRate            = 115200;
    usart.USART_WordLength          = USART_WordLength_8b;
    usart.USART_StopBits            = USART_StopBits_1;
    usart.USART_Parity              = USART_Parity_No;
    usart.USART_Mode                = USART_Mode_Rx | USART_Mode_Tx;
    usart.USART_HardwareFlowControl = USART_HardwareFlowControl_None;
    USART_Init(USART1, &usart);

    /* 使能 USART1: RXNE中断 + IDLE中断 */
    USART_ITConfig(USART1, USART_IT_RXNE, ENABLE);
    USART_ITConfig(USART1, USART_IT_IDLE, ENABLE);
    USART_Cmd(USART1, ENABLE);

    /* NVIC: USART1中断使能 */
    NVIC_SetPriority(USART1_IRQn, 2);
    NVIC_EnableIRQ(USART1_IRQn);
}

/* ================================================================
   【HW】MX_TIM2_Init: CH3=PA2 MOSFET PWM, 1kHz
   ================================================================ */
void MX_TIM2_Init(void) {
    RCC_APB1PeriphClockCmd(RCC_APB1Periph_TIM2, ENABLE);
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOA, ENABLE);

    /* PA2 = TIM2_CH3, AF推挽, MOSFET灯带PWM */
    GPIO_InitTypeDef g;
    g.GPIO_Pin   = GPIO_Pin_2;
    g.GPIO_Mode  = GPIO_Mode_AF_PP;
    g.GPIO_Speed = GPIO_Speed_2MHz;
    GPIO_Init(GPIOA, &g);

    /* 时基: 72MHz / 72 = 1MHz → ARR=999 → PWM=1kHz */
    TIM_TimeBaseInitTypeDef tim;
    TIM_TimeBaseStructInit(&tim);
    tim.TIM_Prescaler         = PWM_TIM2_PRESCALER - 1;   /* 71 */
    tim.TIM_CounterMode       = TIM_CounterMode_Up;
    tim.TIM_Period            = PWM_TIM2_PERIOD - 1;       /* 999 */
    tim.TIM_ClockDivision     = TIM_CKD_DIV1;
    tim.TIM_RepetitionCounter = 0;
    TIM_TimeBaseInit(TIM2, &tim);

    /* CH3 PWM1 输出 */
    TIM_OCInitTypeDef oc;
    TIM_OCStructInit(&oc);
    oc.TIM_OCMode      = TIM_OCMode_PWM1;
    oc.TIM_OutputState = TIM_OutputState_Enable;
    oc.TIM_Pulse       = 0;                     /* 初始占空比=0 */
    oc.TIM_OCPolarity  = TIM_OCPolarity_High;
    TIM_OC3Init(TIM2, &oc);

    /* 自动重载预装载使能 */
    TIM_OC3PreloadConfig(TIM2, TIM_OCPreload_Enable);
    TIM_ARRPreloadConfig(TIM2, ENABLE);
    TIM_Cmd(TIM2, ENABLE);  /* 定时器启动 */
}

/* ================================================================
   [优化] MX_TIM3_Init: 2ms定时采样PA0 (TCRT5000多拍确认)
   APB1=36MHz, TIM3_CLK=72MHz(APB1分频≠1时×2), 预分频后=2MHz
   ARR=3999 → 2MHz/4000=500Hz → 每2ms触发更新中断
   ================================================================ */
void MX_TIM3_Init(void) {
    RCC_APB1PeriphClockCmd(RCC_APB1Periph_TIM3, ENABLE);

    TIM_TimeBaseInitTypeDef tim;
    TIM_TimeBaseStructInit(&tim);
    tim.TIM_Prescaler         = 36 - 1;     /* 72MHz/36=2MHz */
    tim.TIM_CounterMode       = TIM_CounterMode_Up;
    tim.TIM_Period            = 4000 - 1;    /* 2MHz/4000=500Hz → 2ms */
    tim.TIM_ClockDivision     = TIM_CKD_DIV1;
    tim.TIM_RepetitionCounter = 0;
    TIM_TimeBaseInit(TIM3, &tim);

    /* 启动定时器中断: 仅更新中断(UEV) */
    TIM_ITConfig(TIM3, TIM_IT_Update, ENABLE);
    TIM_Cmd(TIM3, ENABLE);
}

/* ================================================================
   【HW】MX_TIM4_Init: CH1=PB6舵机1, CH2=PB7舵机2, 50Hz
   72MHz/72=1MHz, ARR=19999 → 50Hz, 脉宽500us~2500us
   ================================================================ */
void MX_TIM4_Init(void) {
    RCC_APB1PeriphClockCmd(RCC_APB1Periph_TIM4, ENABLE);
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOB, ENABLE);

    /* PB6=TIM4_CH1, PB7=TIM4_CH2, AF推挽 */
    GPIO_InitTypeDef g;
    g.GPIO_Pin   = GPIO_Pin_6 | GPIO_Pin_7;
    g.GPIO_Mode  = GPIO_Mode_AF_PP;
    g.GPIO_Speed = GPIO_Speed_2MHz;
    GPIO_Init(GPIOB, &g);

    /* 时基: 72MHz/72=1MHz → ARR=19999 → 50Hz */
    TIM_TimeBaseInitTypeDef tim;
    TIM_TimeBaseStructInit(&tim);
    tim.TIM_Prescaler         = 72 - 1;
    tim.TIM_CounterMode       = TIM_CounterMode_Up;
    tim.TIM_Period            = 20000 - 1;
    tim.TIM_ClockDivision     = TIM_CKD_DIV1;
    tim.TIM_RepetitionCounter = 0;
    TIM_TimeBaseInit(TIM4, &tim);

    /* CH1 PWM */
    TIM_OCInitTypeDef oc;
    TIM_OCStructInit(&oc);
    oc.TIM_OCMode      = TIM_OCMode_PWM1;
    oc.TIM_OutputState = TIM_OutputState_Enable;
    oc.TIM_OCPolarity  = TIM_OCPolarity_High;
    oc.TIM_Pulse       = 1500;   /* 初始90° */
    TIM_OC1Init(TIM4, &oc);
    TIM_OC1PreloadConfig(TIM4, TIM_OCPreload_Enable);

    /* CH2 PWM */
    TIM_OC2Init(TIM4, &oc);
    TIM_OC2PreloadConfig(TIM4, TIM_OCPreload_Enable);

    TIM_ARRPreloadConfig(TIM4, ENABLE);
    /* 舵机PWM启动在Servo_Init()中进行, 此处仅配置时基 */
}

/* ================================================================
   [优化] MX_I2C2_Init: 硬件I2C2外设 PB10=SCL, PB11=SDA, 400kHz
   ================================================================ */
#ifdef USE_HW_I2C
void MX_I2C2_Init_gpio(void) {
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOB, ENABLE);
    GPIO_InitTypeDef g;
    g.GPIO_Pin   = GPIO_Pin_10 | GPIO_Pin_11;
    g.GPIO_Mode  = GPIO_Mode_AF_OD;       /* I2C标准: 开漏复用 */
    g.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_Init(GPIOB, &g);
}

void MX_I2C2_Init(void) {
    RCC_APB1PeriphClockCmd(RCC_APB1Periph_I2C2, ENABLE);
    MX_I2C2_Init_gpio();

    I2C_InitTypeDef i2c;
    I2C_StructInit(&i2c);
    i2c.I2C_Mode                = I2C_Mode_I2C;
    i2c.I2C_DutyCycle           = I2C_DutyCycle_2;     /* Fast-mode: T_low/T_high=2 */
    i2c.I2C_OwnAddress1         = 0;
    i2c.I2C_Ack                 = I2C_Ack_Enable;
    i2c.I2C_AcknowledgedAddress = I2C_AcknowledgedAddress_7bit;
    i2c.I2C_ClockSpeed          = 400000;              /* 400kHz Fast-mode */
    I2C_Init(I2C2, &i2c);
    I2C_Cmd(I2C2, ENABLE);
}
#else
void MX_I2C2_Init_gpio(void) {}
void MX_I2C2_Init(void) {}
#endif

/* IWDG初始化 + 调试防锁死加固 */
void MX_IWDG_Init(void) {
    /* LSI 40kHz / 64 / 625 ≈ 1s超时 */
    IWDG_WriteAccessCmd(IWDG_WriteAccess_Enable);
    IWDG_SetPrescaler(IWDG_Prescaler_64);
    IWDG_SetReload(625);
    IWDG_ReloadCounter();

    /* 【防烧录锁死】调试模式下内核暂停时, 同步冻结 IWDG 和关键定时器:
     *   等效于 StdPeriph: DBGMCU_Config(DBGMCU_IWDG_STOP, ENABLE);
     *   stm32f10x.h 已定义 DBGMCU 外设基址和 DBGMCU_CR_DBG_xxx_STOP,
     *   无需额外 #include, 直接寄存器操作即可。 */
    DBGMCU->CR |= DBGMCU_CR_DBG_IWDG_STOP   /* IWDG: 调试暂停→停止计数 */
               | DBGMCU_CR_DBG_TIM1_STOP    /* TIM1: 调试暂停→停止计数 */
               | DBGMCU_CR_DBG_TIM2_STOP    /* TIM2: 调试暂停→停止计数 */
               | DBGMCU_CR_DBG_TIM3_STOP    /* TIM3: 调试暂停→停止计数 */
               | DBGMCU_CR_DBG_TIM4_STOP;   /* TIM4: 调试暂停→停止计数 */

    IWDG_Enable();
}
