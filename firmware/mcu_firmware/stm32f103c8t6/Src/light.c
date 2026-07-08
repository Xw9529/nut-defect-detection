/* light.c — BH1750 I2C驱动 + PA2 MOSFET灯带PWM + 自动调光 (StdPeriph)
 * 【硬件基准 2026-06-29】:
 *   BH1750: PB10(SCL) + PB11(SDA)
 *   MOSFET: PA2, TIM2_CH3, 1kHz PWM, 高电平导通
 *
 * 【优化 2026-07-01】I2C驱动重构:
 *   USE_HW_I2C → 硬件I2C2外设 400kHz + 死锁SCL脉冲恢复 + 超时重试 + 数据校验
 *   !USE_HW_I2C → 软件I2C (原实现完整保留, 编译开关一键回滚)
 */
#include "main.h"
#include "light.h"
#include <stdio.h>

/* ---- I2C引脚 (双路径共用) ---- */
#define I2C_SCL_PIN   GPIO_Pin_10
#define I2C_SDA_PIN   GPIO_Pin_11
#define I2C_PORT      GPIOB
#define BH1750_ADDR   0x23    /* ADDR=L, 7-bit */

/* ---- 全局状态 (双路径共用) ---- */
static float   g_last_lux       = -1.0f;
static uint8_t g_bh1750_fault   = 0;
static uint8_t g_auto_enabled   = 0;
static uint8_t g_manual_bright  = 50;
static int     g_fault_count    = 0;
static uint8_t g_bus_locked     = 0;

/* BH1750 3点滑动平均滤波 */
static float   g_lux_filter_buf[3] = {0};
static uint8_t g_lux_filter_idx    = 0;
static uint8_t g_lux_filter_full   = 0;

volatile uint8_t g_last_lux_bright = 0;

/* ================================================================
   SW I2C 路径: Light_RecoverBus 空实现 (无死锁恢复机制)
   ================================================================ */
#ifndef USE_HW_I2C
uint8_t Light_RecoverBus(void) { return 1; }
#endif
uint8_t Light_IsBusLocked(void){ return g_bus_locked; }
int     Light_GetFaultCount(void){ return g_fault_count; }

/* ================================================================
   BH1750 滑动平均滤波 (双路径共用)
   ================================================================ */
static float bh1750_filtered(float raw) {
    if (raw < 0) return raw;
    g_lux_filter_buf[g_lux_filter_idx] = raw;
    g_lux_filter_idx = (g_lux_filter_idx + 1) % 3;
    if (g_lux_filter_idx == 0) g_lux_filter_full = 1;
    if (!g_lux_filter_full) return raw;
    float sum = 0;
    for (int i = 0; i < 3; i++) sum += g_lux_filter_buf[i];
    return sum / 3.0f;
}

static float bh1750_read_filtered(void);

/* ================================================================
   Light_GetLux: 统一入口, 含数据合法性校验
   ================================================================ */
/* [Fault3-Fix] 全局最后一次有效光照值: -1=从未读取成功, >=0=有效读数 */
static float g_last_valid_lux = -1.0f;

float Light_GetLux(void) {
    float raw = bh1750_read_filtered();
    if (raw < 0) {
        g_fault_count++;
        g_bh1750_fault = (g_fault_count >= 5) ? 1 : 0;
        /* [Fault3-Fix] 读取失败时返回上次有效值兜底, 不再锁死 g_last_lux=-1 */
        if (g_last_valid_lux >= 0) {
            g_last_lux = g_last_valid_lux;
            return g_last_valid_lux;
        }
        return g_last_lux;  /* 从未读到有效值, 返回-1供AutoAdjust安全处理 */
    }
    if (raw > BH1750_MAX_VALID_LUX) {
        g_fault_count++;
        if (g_last_valid_lux >= 0) return g_last_valid_lux;
        return g_last_lux;
    }
    /* 有效读取: 清零故障计数, 更新有效值缓存 */
    g_fault_count = 0;
    g_bh1750_fault = 0;
    g_last_lux = raw;
    g_last_valid_lux = raw;  /* [Fault3-Fix] 保存最后有效值 */
    return raw;
}

uint8_t Light_IsDeviceOk(void) { return !g_bh1750_fault; }

/* ====================================================================
   【路径A】硬件I2C2 实现 (StdPeriph: PB10=SCL/PB11=SDA, 400kHz)
   ==================================================================== */
#ifdef USE_HW_I2C

/* ---- 硬件I2C Master Transmit (带超时) ---- */
static uint8_t i2c2_safe_transmit(uint16_t devAddr, uint8_t* pData, uint16_t sz, uint32_t timeout_ms) {
    uint32_t start_tick = GetTick();

    /* 发送 START + 从机地址(写) */
    I2C_GenerateSTART(I2C2, ENABLE);
    while (!I2C_CheckEvent(I2C2, I2C_EVENT_MASTER_MODE_SELECT)) {
        if ((uint32_t)(GetTick() - start_tick) > timeout_ms) {
            I2C_GenerateSTOP(I2C2, ENABLE);
            return 1;
        }
    }

    I2C_Send7bitAddress(I2C2, devAddr, I2C_Direction_Transmitter);
    start_tick = GetTick();
    while (!I2C_CheckEvent(I2C2, I2C_EVENT_MASTER_TRANSMITTER_MODE_SELECTED)) {
        if ((uint32_t)(GetTick() - start_tick) > timeout_ms) {
            I2C_GenerateSTOP(I2C2, ENABLE);
            return 1;
        }
    }

    /* 发送数据字节 */
    for (uint16_t i = 0; i < sz; i++) {
        I2C_SendData(I2C2, pData[i]);
        start_tick = GetTick();
        while (!I2C_CheckEvent(I2C2, I2C_EVENT_MASTER_BYTE_TRANSMITTED)) {
            if ((uint32_t)(GetTick() - start_tick) > timeout_ms) {
                I2C_GenerateSTOP(I2C2, ENABLE);
                return 1;
            }
        }
    }

    I2C_GenerateSTOP(I2C2, ENABLE);
    return 0;
}

/* ---- 硬件I2C Master Receive (带超时) ---- */
static uint8_t i2c2_safe_receive(uint16_t devAddr, uint8_t* pData, uint16_t sz, uint32_t timeout_ms) {
    uint32_t start_tick = GetTick();

    I2C_GenerateSTART(I2C2, ENABLE);
    while (!I2C_CheckEvent(I2C2, I2C_EVENT_MASTER_MODE_SELECT)) {
        if ((uint32_t)(GetTick() - start_tick) > timeout_ms) {
            I2C_GenerateSTOP(I2C2, ENABLE);
            return 1;
        }
    }

    I2C_Send7bitAddress(I2C2, devAddr, I2C_Direction_Receiver);
    start_tick = GetTick();
    while (!I2C_CheckEvent(I2C2, I2C_EVENT_MASTER_RECEIVER_MODE_SELECTED)) {
        if ((uint32_t)(GetTick() - start_tick) > timeout_ms) {
            I2C_GenerateSTOP(I2C2, ENABLE);
            return 1;
        }
    }

    for (uint16_t i = 0; i < sz; i++) {
        if (i == sz - 1) {
            I2C_AcknowledgeConfig(I2C2, DISABLE);  /* 最后一个字节NACK */
        }
        start_tick = GetTick();
        while (!I2C_CheckEvent(I2C2, I2C_EVENT_MASTER_BYTE_RECEIVED)) {
            if ((uint32_t)(GetTick() - start_tick) > timeout_ms) {
                I2C_GenerateSTOP(I2C2, ENABLE);
                return 1;
            }
        }
        pData[i] = I2C_ReceiveData(I2C2);
    }

    I2C_GenerateSTOP(I2C2, ENABLE);
    I2C_AcknowledgeConfig(I2C2, ENABLE);  /* 恢复ACK使能 */
    return 0;
}

/* 【M-01修复】I2C2总线死锁恢复: DWT μs级延时 */
static uint8_t I2C2_BusRecovery(void) {
    g_bus_locked = 1;

    /* Step1: 关闭I2C2, 将PB10/PB11临时切换为GPIO开漏 */
    I2C_Cmd(I2C2, DISABLE);
    I2C_DeInit(I2C2);

    GPIO_InitTypeDef g;
    g.GPIO_Pin   = GPIO_Pin_10 | GPIO_Pin_11;
    g.GPIO_Mode  = GPIO_Mode_Out_OD;
    g.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_Init(GPIOB, &g);

    /* DWT延时初始化 */
    if (!(CoreDebug->DEMCR & CoreDebug_DEMCR_TRCENA_Msk)) {
        CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
        DWT->CYCCNT = 0;
        DWT->CTRL  |= DWT_CTRL_CYCCNTENA_Msk;
    }
    #define BUS_DLY() do { \
        uint32_t _s = DWT->CYCCNT; \
        while ((DWT->CYCCNT - _s) < 360); \
    } while(0)

    /* Step2: SDA初始状态检测 */
    if (GPIO_ReadInputDataBit(GPIOB, GPIO_Pin_11) == Bit_SET) {
        MX_I2C2_Init_gpio();  /* 恢复I2C2复用配置 */
        g_bus_locked = 0;
        return 1;
    }

    /* Step3: 发送最多9个SCL脉冲 */
    for (int i = 0; i < 9; i++) {
        GPIO_ResetBits(GPIOB, GPIO_Pin_10);  /* SCL低 */
        BUS_DLY();
        GPIO_SetBits(GPIOB, GPIO_Pin_10);    /* SCL高 */
        BUS_DLY();
        if (GPIO_ReadInputDataBit(GPIOB, GPIO_Pin_11) == Bit_SET) {
            break;
        }
    }

    /* Step4: STOP条件 */
    GPIO_SetBits(GPIOB, GPIO_Pin_10);  /* SCL=H */
    BUS_DLY();
    GPIO_SetBits(GPIOB, GPIO_Pin_11);  /* SDA=H (STOP) */

    #undef BUS_DLY

    /* Step5: 恢复I2C2外设 */
    MX_I2C2_Init_gpio();
    I2C_Cmd(I2C2, ENABLE);
    g_bus_locked = 0;
    return 1;
}

/* BH1750初始化: 硬件I2C2路径 */
/* 修复P0-2：初始化重试耗尽后调用I2C总线恢复 */
static uint8_t bh1750_init_hw(void) {
    uint8_t cmd = 0x10;  /* 连续高分辨率模式 */
    for (int retry = 0; retry < BH1750_MAX_RETRIES; retry++) {
        if (i2c2_safe_transmit(BH1750_ADDR<<1, &cmd, 1, 50) == 0) {
            g_bh1750_fault = 0;
            g_fault_count  = 0;
            return 1;
        }
        Delay_ms(BH1750_RETRY_DELAY_MS);
    }
    /* 修复P0-2：初始化重试耗尽→总线恢复→再次尝试初始化 */
    I2C2_BusRecovery();
    if (i2c2_safe_transmit(BH1750_ADDR<<1, &cmd, 1, 50) == 0) {
        g_bh1750_fault = 0;
        g_fault_count  = 0;
        return 1;
    }
    g_bh1750_fault = 1;
    g_fault_count  = BH1750_MAX_RETRIES;
    return 0;
}

/* BH1750读取: 硬件I2C2路径 */
/* 修复P0-2：读取重试耗尽后调用I2C总线恢复+重新初始化传感器，防止总线永久锁死 */
static float bh1750_read_hw(void) {
    uint8_t buf[2] = {0};
    for (int retry = 0; retry < BH1750_MAX_RETRIES; retry++) {
        if (i2c2_safe_receive((BH1750_ADDR<<1)|1, buf, 2, 50) == 0) {
            return ((uint16_t)buf[0]<<8 | buf[1]) / 1.2f;
        }
        Delay_ms(BH1750_RETRY_DELAY_MS);
    }
    /* 修复P0-2：重试耗尽→总线恢复→重新初始化传感器→最后尝试一次读取 */
    I2C2_BusRecovery();
    bh1750_init_hw();
    if (i2c2_safe_receive((BH1750_ADDR<<1)|1, buf, 2, 50) == 0) {
        return ((uint16_t)buf[0]<<8 | buf[1]) / 1.2f;
    }
    return -1.0f;
}

static float bh1750_read_filtered(void) {
    return bh1750_filtered(bh1750_read_hw());
}

uint8_t Light_RecoverBus(void) { return I2C2_BusRecovery(); }

void Light_Init(void) {
    bh1750_init_hw();

    /* PA2=TIM2_CH3 PWM启动 */
    TIM_Cmd(TIM2, ENABLE);
}

/* ====================================================================
   【路径B】软件I2C (原实现完整保留, #else分支)
   ==================================================================== */
#else  /* !USE_HW_I2C */

#define I2C_TIMEOUT_CYCLES  5000u

static void i2c_dly_init(void) {
    if (!(CoreDebug->DEMCR & CoreDebug_DEMCR_TRCENA_Msk)) {
        CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
        DWT->CYCCNT = 0;
        DWT->CTRL  |= DWT_CTRL_CYCCNTENA_Msk;
    }
}
static void i2c_dly(void) {
    uint32_t start = DWT->CYCCNT;
    while ((DWT->CYCCNT - start) < 360);
}

static void scl_h(void) { GPIO_SetBits(I2C_PORT, I2C_SCL_PIN); }
static void scl_l(void) { GPIO_ResetBits(I2C_PORT, I2C_SCL_PIN); }
static void sda_h(void) { GPIO_SetBits(I2C_PORT, I2C_SDA_PIN); }
static void sda_l(void) { GPIO_ResetBits(I2C_PORT, I2C_SDA_PIN); }
static uint8_t sda_r(void){ return (GPIO_ReadInputDataBit(I2C_PORT, I2C_SDA_PIN) == Bit_SET) ? 1 : 0; }

static void sda_out(void) {
    GPIO_InitTypeDef g;
    g.GPIO_Pin = I2C_SDA_PIN; g.GPIO_Mode = GPIO_Mode_Out_OD; g.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_Init(I2C_PORT, &g);
}
static void sda_in(void) {
    GPIO_InitTypeDef g;
    g.GPIO_Pin = I2C_SDA_PIN; g.GPIO_Mode = GPIO_Mode_IN_FLOATING;
    GPIO_Init(I2C_PORT, &g);
}

static void i2c_start(void){ sda_out(); sda_h(); scl_h(); i2c_dly(); sda_l(); i2c_dly(); scl_l(); }
static void i2c_stop(void) { sda_out(); sda_l(); scl_h(); i2c_dly(); sda_h(); i2c_dly(); }

static uint8_t i2c_write(uint8_t d) {
    sda_out();
    for(int i=7;i>=0;i--) {
        (d&(1<<i))?sda_h():sda_l(); i2c_dly(); scl_h(); i2c_dly(); scl_l();
    }
    sda_in(); i2c_dly(); scl_h();
    uint32_t timeout = I2C_TIMEOUT_CYCLES;
    uint8_t ack = 1;
    while (timeout--) { if (sda_r() == 0) { ack = 0; break; } }
    i2c_dly(); scl_l(); sda_out();
    return ack;
}

static uint8_t i2c_read(uint8_t ack) {
    uint8_t d=0; sda_in();
    for(int i=7;i>=0;i--) {
        scl_h(); i2c_dly();
        if(sda_r()) d|=(1<<i);
        scl_l(); i2c_dly();
    }
    sda_out(); ack?sda_l():sda_h(); i2c_dly(); scl_h(); i2c_dly(); scl_l();
    return d;
}

/* 软件I2C版BH1750 */
static uint8_t bh1750_init_sw(void) {
    for (int retry = 0; retry < BH1750_MAX_RETRIES; retry++) {
        i2c_start();
        if(i2c_write(BH1750_ADDR<<1)==0 && i2c_write(0x10)==0) {
            i2c_stop();
            g_bh1750_fault = 0;
            g_fault_count  = 0;
            return 1;
        }
        i2c_stop();
        Delay_ms(BH1750_RETRY_DELAY_MS);
    }
    g_bh1750_fault = 1;
    g_fault_count  = BH1750_MAX_RETRIES;
    return 0;
}

static float bh1750_read_sw(void) {
    for (int retry = 0; retry < BH1750_MAX_RETRIES; retry++) {
        i2c_start();
        if(i2c_write((BH1750_ADDR<<1)|1)==0) {
            uint8_t hi=i2c_read(1), lo=i2c_read(0);
            i2c_stop();
            return ((uint16_t)hi<<8|lo)/1.2f;
        }
        i2c_stop();
        Delay_ms(BH1750_RETRY_DELAY_MS);
    }
    return -1.0f;
}

static float bh1750_read_filtered(void) {
    return bh1750_filtered(bh1750_read_sw());
}

void Light_Init(void) {
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOB, ENABLE);
    GPIO_InitTypeDef g;
    g.GPIO_Mode = GPIO_Mode_Out_OD; g.GPIO_Speed = GPIO_Speed_50MHz;
    g.GPIO_Pin = I2C_SCL_PIN | I2C_SDA_PIN;
    GPIO_Init(I2C_PORT, &g);
    scl_h(); sda_h();
    i2c_dly_init();

    /* PWM启动 */
    TIM_Cmd(TIM2, ENABLE);
    bh1750_init_sw();
}

#endif /* USE_HW_I2C */

/* ================================================================
   MOSFET PWM + 自动调光 (双路径共用)
   ================================================================ */
void MOSFET_SetPWM(int pct) {
    if(pct<0)pct=0; if(pct>100)pct=100;
    uint16_t pulse = (uint32_t)pct * PWM_TIM2_PERIOD / PWM_MAX_PCT;
    TIM_SetCompare3(TIM2, pulse);
    g_last_lux_bright = (uint8_t)pct;
}

void MOSFET_Off(void) {
    TIM_SetCompare3(TIM2, 0);
    g_last_lux_bright = 0;
}

void Light_SetAuto(void)   { g_auto_enabled = 1; }
void Light_SetManual(int pct) {
    g_auto_enabled = 0;
    if(pct<0)pct=0; if(pct>100)pct=100;
    g_manual_bright = pct;
    MOSFET_SetPWM(pct);
}
void Light_Off(void) { g_auto_enabled = 0; MOSFET_Off(); }
uint8_t Light_IsAuto(void) { return g_auto_enabled; }

/* 【H-01修复】自动调光迟滞控制 */
#define LIGHT_AUTO_LUX_HIGH_ON    200.0f
#define LIGHT_AUTO_LUX_HIGH_OFF   180.0f
#define LIGHT_AUTO_LUX_LOW_ON      40.0f
#define LIGHT_AUTO_LUX_LOW_OFF     70.0f

/* [Fault3-Fix] 自动调光: 读取实时 lux → 迟滞控制 → 动态 PWM
 *   不再因 g_last_lux=-1 锁定固定亮度。BH1750 读取失败时保持当前 PWM 不变。 */
void Light_AutoAdjust(void) {
    if(!g_auto_enabled) return;
    float lux = g_last_lux;

    /* lux<0=BH1750从未读到有效值: 保持当前PWM不变, 等待传感器恢复 */
    if(lux < 0) return;

    static int last_pct = -1;
    int pct;

    /* 迟滞控制: HIGH>=200关, LOW<=40全亮, 中间线性插值 */
    if (lux >= LIGHT_AUTO_LUX_HIGH_ON) {
        pct = 0;
    } else if (lux >= LIGHT_AUTO_LUX_HIGH_OFF && last_pct == 0) {
        pct = 0;
    } else if (lux <= LIGHT_AUTO_LUX_LOW_ON) {
        pct = 100;
    } else if (lux <= LIGHT_AUTO_LUX_LOW_OFF && last_pct == 100) {
        pct = 100;
    } else {
        pct = (int)((LIGHT_AUTO_LUX_HIGH_ON - lux) * 100.0f
                    / (LIGHT_AUTO_LUX_HIGH_ON - LIGHT_AUTO_LUX_LOW_ON));
        if (pct < 0) pct = 0; if (pct > 100) pct = 100;
    }

    if (pct != last_pct) {
        MOSFET_SetPWM(pct);
        last_pct = pct;
    }
}

/* 【M-02修复】非阻塞PWM自检 */
int Light_SelfTest(void) {
    uint16_t saved_pulse = TIM_GetCapture3(TIM2);
    MOSFET_SetPWM(50);
    uint32_t cnt1 = TIM_GetCounter(TIM2);
    uint32_t cnt2 = TIM_GetCounter(TIM2);
    TIM_SetCompare3(TIM2, saved_pulse);
    return (cnt1 != cnt2) ? 1 : 0;
}
