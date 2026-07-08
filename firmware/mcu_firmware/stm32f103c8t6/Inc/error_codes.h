#ifndef STM32_ERROR_CODES_H
#define STM32_ERROR_CODES_H
#include <stdint.h>

/* ================================================================
   error_codes.h — STM32 统一错误码定义 (与RK3588端完全对齐)
   编码规则: [模块2位][类型2位][具体2位]
   竞赛评审: 双向错误码一致, 快速定位问题
   ================================================================ */

/* ---- 通用 ---- */
#define ERR_SUCCESS              0x0000  /* 正常 */

/* ---- 10: 串口通信 ---- */
#define ERR_SERIAL_TIMEOUT       0x1001  /* 串口发送超时 */
#define ERR_SERIAL_OVERRUN       0x1002  /* 串口接收溢出 */
#define ERR_SERIAL_FRAME         0x1003  /* 帧错误(波特率不匹配) */
#define ERR_SERIAL_CS_FAIL       0x1004  /* XOR校验失败(电磁干扰/接线不良) */
#define ERR_SERIAL_RESET         0x1005  /* [CRITICAL-8] 连续CS失败→缓冲区重置 */

/* ---- 20: BH1750光照传感器 ---- */
#define ERR_BH1750_I2C_NAK       0x2001  /* I2C无应答 */
#define ERR_BH1750_I2C_TIMEOUT   0x2002  /* I2C超时 */
#define ERR_BH1750_READ_NEG      0x2003  /* 读数<0: 传感器故障或未初始化 */
#define ERR_BH1750_INIT_FAIL     0x2004  /* 初始化失败 */

/* ---- 30: 传感器(TCRT5000+槽型) ---- */
#define ERR_TCRT5000_STUCK_LOW   0x3001  /* PA0持续低电平 */
#define ERR_TCRT5000_STUCK_HIGH  0x3002  /* PA0持续高电平 */
#define ERR_SLOT_NO_COUNT        0x3003  /* 槽型传感器不计数 */
#define ERR_SLOT_OVERFLOW        0x3004  /* 计数溢出 */

/* ---- 40: 执行器(舵机/PWM/蜂鸣器) ---- */
#define ERR_SERVO_TIM2_FAIL      0x4001  /* TIM2 PWM启动失败 */
#define ERR_PWM_TIM3_FAIL        0x4002  /* TIM3 PWM启动失败 */
#define ERR_BUZZER_STUCK         0x4003  /* 蜂鸣器引脚异常 */

/* ---- 50: 灯带/MOSFET ---- */
#define ERR_MOSFET_OVERCURRENT   0x5001  /* MOSFET过流保护触发(>2A) */
#define ERR_LIGHT_PWM_STOPPED    0x5002  /* 灯带PWM计数器停转 */

/* ---- 90: 系统 ---- */
#define ERR_IWDG_INIT_FAIL       0x9001  /* 独立看门狗初始化失败 */
#define ERR_CLOCK_HSE_FAIL       0x9002  /* 外部晶振失败 */
#define ERR_CLOCK_PLL_FAIL       0x9003  /* PLL锁相环失败 */
#define ERR_SELFTEST_FAIL        0x9004  /* 上电自检失败 */

/* ---- 日志等级 ---- */
#define LOG_LEVEL_ERROR  0
#define LOG_LEVEL_WARN   1
#define LOG_LEVEL_INFO   2
#define LOG_LEVEL_DEBUG  3

#ifndef CURRENT_LOG_LEVEL
#define CURRENT_LOG_LEVEL  LOG_LEVEL_INFO
#endif

void log_printf(const char* level, const char* module, uint16_t err_code,
                const char* fmt, ...);

#define LOG_ERROR(mod, code, fmt, ...) \
    do { if (CURRENT_LOG_LEVEL >= LOG_LEVEL_ERROR) \
        log_printf("ERROR", mod, code, fmt, ##__VA_ARGS__); } while(0)

#define LOG_WARN(mod, code, fmt, ...) \
    do { if (CURRENT_LOG_LEVEL >= LOG_LEVEL_WARN) \
        log_printf("WARN", mod, code, fmt, ##__VA_ARGS__); } while(0)

#define LOG_INFO(mod, fmt, ...) \
    do { if (CURRENT_LOG_LEVEL >= LOG_LEVEL_INFO) \
        log_printf("INFO", mod, 0, fmt, ##__VA_ARGS__); } while(0)

#define LOG_DEBUG(mod, fmt, ...) \
    do { if (CURRENT_LOG_LEVEL >= LOG_LEVEL_DEBUG) \
        log_printf("DEBUG", mod, 0, fmt, ##__VA_ARGS__); } while(0)

#define LOG_ERR_BH1750(code) \
    LOG_ERROR("BH1750", code, \
        code==ERR_BH1750_I2C_NAK ? "I2C无应答: 检查GY-30模块VCC/GND/SDA/SCL接线" : \
        code==ERR_BH1750_I2C_TIMEOUT ? "I2C超时: SDA被拉死, 检查上拉电阻/模块是否损坏" : \
        code==ERR_BH1750_READ_NEG ? "读数异常: BH1750未初始化或故障" : "未知BH1750错误")

#define LOG_ERR_SERIAL(code) \
    LOG_ERROR("SERIAL", code, \
        code==ERR_SERIAL_TIMEOUT ? "串口发送超时: 检查TX/RX交叉接线与GND共地" : \
        code==ERR_SERIAL_CS_FAIL ? "XOR校验失败: 检查接线质量/波特率匹配/电磁干扰" : \
        "未知串口错误")

#endif
