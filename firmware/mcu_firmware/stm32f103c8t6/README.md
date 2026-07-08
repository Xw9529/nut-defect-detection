# STM32F103C8T6 协处理器固件

> **库**: STM32F10x_StdPeriph_Lib_V3.5.0 (2026-07-02 HAL→标准库全量迁移, 零 HAL 残留)

## 引脚接线表 (硬件基准 2026-06-29)

| STM32 引脚 | 功能             | 说明                              |
|-----------|-----------------|-----------------------------------|
| PA0       | GPIO_IPU        | TCRT5000 工件到位检测 (TIM3 2ms采样) |
| PA1       | GPIO_Out_PP     | LED1 红灯, 共阴高电平点亮            |
| PA2       | TIM2_CH3        | MOSFET 灯带 PWM, 1kHz, 0~100%      |
| PA4       | GPIO_IPU        | 槽型传感器 过料计数 (TIM3 2ms采样)    |
| PA9       | USART1 TX       | → 接 RK3588 ttyS4 RX              |
| PA10      | USART1 RX       | ← 接 RK3588 ttyS4 TX              |
| PB0       | GPIO_Out_PP     | 蜂鸣器, 低电平触发, 默认高电平关闭     |
| PB1       | GPIO_Out_PP     | LED2 绿灯, 共阴高电平点亮            |
| PB6       | TIM4_CH1        | 舵机1 PWM, 50Hz, 0~180°           |
| PB7       | TIM4_CH2        | 舵机2 PWM, 50Hz, 0~180°           |
| PB10      | I2C2_SCL        | BH1750 SCL (SW I2C 或 HW I2C2)     |
| PB11      | I2C2_SDA        | BH1750 SDA (SW I2C 或 HW I2C2)     |

## RK3588 ↔ STM32 交叉连接

```
RK3588 /dev/ttyS4 TX ───── PA10 (USART1 RX)
RK3588 /dev/ttyS4 RX ───── PA9  (USART1 TX)
RK3588 GND          ───── STM32 GND
```

## 通信协议 (XOR 校验和)

所有指令格式: `CMD:ARGS:CS\n`，CS = 命令行所有字符逐字节异或，2位十六进制小写。

| 指令                     | 功能              |
|-------------------------|------------------|
| LED:1:ON / LED:1:OFF    | LED1 红灯开关      |
| LED:2:ON / LED:2:OFF    | LED2 绿灯开关      |
| BUZZER:ON / BUZZER:OFF  | 蜂鸣器             |
| BUZZER:PATTERN:\<0~2\>   | 蜂鸣模式 (0=轻/1=普通/2=严重) |
| SERVO:\<0~180\>          | 双舵机同步角度      |
| LIGHT:SET:\<0~100\>      | 手动灯带亮度        |
| LIGHT:AUTO              | 开启自动调光        |
| LIGHT:OFF               | 关闭灯带+自动调光    |
| LIGHT:ALARM:\<0~3\>      | 灯光告警模式        |
| LIGHT:ALARM:OFF          | 停止灯光告警        |
| SENSOR:GET              | 查询光照/亮度/过料计数 |
| SLOT:RESET              | 复位工件计数        |
| MOS:\<ch\>:\<0~100\>      | MOSFET 灯带亮度    |
| MOS:ALL:OFF              | 全部MOS关断         |
| SELFTEST                 | 上电自检            |
| WORKPIECE:READY          | 工件到位主动上报 (STM→RK) |

## 编译

- **Keil uVision5**: 参考 `标准库工程配置说明.md`
- **GCC**: `make && make flash`
- 全局宏: `STM32F10X_MD,USE_STDPERIPH_DRIVER`

## 验证

```bash
echo "LED:1:ON"    > /dev/ttyS4
echo "SERVO:90"    > /dev/ttyS4
echo "LIGHT:SET:80" > /dev/ttyS4
echo "SENSOR:GET"  > /dev/ttyS4    # 返回 SENSOR:150.0:80:42:XX
echo "SELFTEST"    > /dev/ttyS4
```
