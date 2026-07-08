# STM32外设底板 — PCB设计需求说明书

> 提取自: `mcu_firmware/stm32f103c8t6/` 全部固件代码 + `config/` 配置文件
> 提取日期: 2026-06-29 | 版本: v1.0

---

## 一、系统概述

### 1.1 主控芯片

| 属性 | 值 | 代码出处 |
|------|-----|---------|
| 芯片型号 | **STM32F103C8T6** | `mcu_firmware/.../README.md` |
| 封装 | **LQFP-48** (48引脚) | STM32F103C8 标准封装 |
| 内核 | ARM Cortex-M3 32-bit | — |
| 主时钟源 | **HSE 8MHz 外部晶振** | `main.c:71` `.HSEState=RCC_HSE_ON` |
| PLL倍频 | ×9 | `main.c:76` `RCC_PLL_MUL9` |
| 系统时钟 | **72MHz** (SYSCLK) | `main.c:83` `SYSCLKSOURCE_PLLCLK` |
| AHB分频 | /1 (HCLK=72MHz) | `main.c:84` `AHBCLKDivider=RCC_SYSCLK_DIV1` |
| APB1分频 | /2 (PCLK1=36MHz, TIM2/4在此总线上) | `main.c:85` `APB1CLKDivider=RCC_HCLK_DIV2` |
| APB2分频 | /1 (PCLK2=72MHz, USART1在此总线上) | `main.c:86` `APB2CLKDivider=RCC_HCLK_DIV1` |
| Flash等待周期 | 2 (72MHz≥48MHz要求) | `main.c:87` `FLASH_LATENCY_2` |
| 看门狗 | **IWDG, 1s超时** (LSI 40kHz/64/625) | `main.c:97-99` |

### 1.2 系统架构

```
RK3588主控 ──UART总线── STM32F103C8T6 ──┐
       (Linux)   115200/8N1   (外设协处理器)  │
                                        ├── LED1红(PA1)
                                        ├── LED2绿(PB1)
                                        ├── 有源蜂鸣器(PB0)
                                        ├── MG996R舵机1(PB6)
                                        ├── MG996R舵机2(PB7)
                                        ├── MOSFET灯带(PA2)
                                        ├── TCRT5000工件检测(PA0)
                                        ├── 槽型传感器(PB4? 见注)
                                        └── BH1750光照(PB10/PB11)
```

**通信协议**: 所有外设控制通过 `CMD:ARGS:CS\n` 格式串口指令下发，XOR校验 (`uart_parse.c:37-87`)

---

## 二、引脚分配总表

### 2.1 PA端口 (GPIOA)

| 引脚 | 功能 | 复用外设 | 模式 | 有效电平 | 上电默认 | 模块 | 代码出处 |
|------|------|----------|------|---------|---------|------|---------|
| **PA0** | TCRT5000工件检测 | EXTI0 | IT_FALLING + Pull-up | 下降沿(高→低)触发 | 上拉=3.3V | Sensor | `sensor.c:22-27` |
| **PA1** | LED1红 | GPIO | Output PP | **高电平点亮** | 低电平(熄灭) | LED | `main.c:195-198` |
| **PA2** | MOSFET灯带PWM | **TIM2_CH3** | AF_PP | 高电平导通 | PWM占空比0% | Light | `main.c:205-210` |
| **PA4** | 槽型传感器过料计数 | EXTI4 | IT_FALLING + Pull-up | 下降沿(高→低)触发 | 上拉=3.3V | Sensor | `sensor.c:22-27` |
| **PA9** | USART1 TX | USART1_TX | AF_PP | — | — | UART | `main.c:174-179` |
| **PA10** | USART1 RX | USART1_RX | Input Float | — | — | UART | `main.c:180-181` |
| **PA13** | SWDIO (调试) | SWDIO | 保留 | — | — | Debug | `mcu_firmware/.../README.md:13` |
| **PA14** | SWCLK (调试) | SWCLK | 保留 | — | — | Debug | `mcu_firmware/.../README.md:14` |

### 2.2 PB端口 (GPIOB)

| 引脚 | 功能 | 复用外设 | 模式 | 有效电平 | 上电默认 | 模块 | 代码出处 |
|------|------|----------|------|---------|---------|------|---------|
| **PB0** | 有源蜂鸣器 | GPIO | Output PP | **低电平触发鸣叫** | 高电平(关闭) | Buzzer | `main.c:194-200` |
| **PB1** | LED2绿 | GPIO | Output PP | **高电平点亮** | 低电平(熄灭) | LED | `main.c:194-200` |
| **PB6** | 舵机1 PWM | **TIM4_CH1** | AF_PP | 脉宽500~2500μs控制角度 | 1500us(中位) | Servo | `main.c:234-240` |
| **PB7** | 舵机2 PWM | **TIM4_CH2** | AF_PP | 脉宽500~2500μs控制角度 | 1500us(中位) | Servo | `main.c:234-240` |
| **PB10** | BH1750 SCL | 软件I2C | Output OD | — | 高电平(OD) | Light | `light.c:15-18` |
| **PB11** | BH1750 SDA | 软件I2C | Output OD (双向) | — | 高电平(OD) | Light | `light.c:15-18` |

### 2.3 空闲可用引脚

以下引脚在当前固件中**未使用**，可作预留扩展：

| 引脚 | 备注 |
|------|------|
| PA3, PA5, PA6, PA7 | 空闲 |
| PB3(PB3/JTDO), PB4(PB4/JNTRST), PB5 | 空闲 |
| PB8, PB9, PB12, PB13, PB14, PB15 | 空闲 |

> **注**: PB3/4 与 JTAG 调试口复用，若需用作GPIO需在CubeIDE中禁用JTAG、仅保留SWD。

### 2.4 电源与共地

| 网络 | STM32引脚 | 连接目标 | 说明 |
|------|----------|---------|------|
| VDD | 1, 9, 24, 36, 48 | 3.3V 电源 | 滤波电容: 每对VDD/VSS各0.1μF+4.7μF |
| VSS | 8, 23, 35, 47 | GND | |
| VDDA | 5 | 3.3V 模拟电源 | 0.1μF+1μF滤波 |
| VSSA | 4 | GND | |
| VBAT | 2 | 3.3V (可接纽扣电池) | 若不用RTC, 直接接3.3V |
| NRST | 4 | 10kΩ上拉至3.3V + 0.1μF到GND | 复位电路 |
| BOOT0 | 44 | 10kΩ下拉至GND | Flash启动 |
| BOOT1 | 20 | 10kΩ下拉至GND | |

### 2.5 晶振

| 元件 | 引脚(OSC_IN/OSC_OUT) | 频率 | 负载电容 |
|------|---------------------|------|---------|
| HSE晶振 | PD0/PD1 (5/6) | 8MHz | 22pF ×2 |
| LSE晶振 | PC14/PC15 (3/4) | 32.768kHz (可选RTC) | 若不用可悬空 |

---

## 三、外设详细参数

### 3.1 串口通信 (USART1)

| 参数 | 值 | 代码出处 |
|------|-----|---------|
| 串口号 | **USART1** | `main.c:178` `.Instance=USART1` |
| TX引脚 | **PA9** (AF_PP) | `main.c:174-175` |
| RX引脚 | **PA10** (Input Float) | `main.c:180-181` |
| 波特率 | **115200** | `main.c:179` `.BaudRate=115200` |
| 数据位 | **8** | `main.c:179` `.WordLength=UART_WORDLENGTH_8B` |
| 停止位 | **1** | `main.c:180` `.StopBits=UART_STOPBITS_1` |
| 校验位 | **None** | `main.c:180` `.Parity=UART_PARITY_NONE` |
| 流控 | **无** | `main.c:181` `.HwFlowCtl=UART_HWCONTROL_NONE` |
| 过采样 | 16倍 | `main.c:182` `.OverSampling=UART_OVERSAMPLING_16` |
| 接收方式 | 空闲中断 `HAL_UARTEx_ReceiveToIdle_IT` | `main.c:107` |
| 接收缓冲 | 环形缓冲 256 字节 | `uart_parse.h:5` `#define RX_BUF_SIZE 256` |

**协议帧格式** (`uart_parse.c:37-87`):
```
CMD:ARGS:CS\n
  CMD  = 命令字 (如 LED, SERVO, BUZZER, LIGHT, MOS, SENSOR, SELFTEST)
  ARGS = 参数 (如 1:ON, 90, SET:80)
  CS   = 2位十六进制 XOR 校验和 (命令行逐字节异或, 不含\n)
         例: LED:1:ON → XOR('L'^'E'^'D'^':'^'1'^':'^'O'^'N') = 0xa3 → "a3"
```

**交叉接线要求**: RK3588 TX ↔ STM32 PA10(RX), RK3588 RX ↔ STM32 PA9(TX), 双方GND必须共地

### 3.2 PWM输出

#### 3.2.1 舵机 PWM (TIM4, 50Hz)

| 参数 | 值 | 代码出处 |
|------|-----|---------|
| 定时器 | **TIM4** | `main.c:243` `.Instance=TIM4` |
| 通道 | **CH1=PB6** (舵机1), **CH2=PB7** (舵机2) | `main.c:234-240` |
| GPIO模式 | AF_PP (复用推挽) | `main.c:236` `.Mode=GPIO_MODE_AF_PP` |
| PWM模式 | PWM1, 高有效 | `main.c:251-252` |
| 计数频率 | **1MHz** (72MHz/72) | `main.c:244-245` `.Prescaler=72-1` |
| 自动重载 | **ARR=19999** | `main.c:246` `.Period=20000-1` |
| PWM频率 | **50Hz** (1MHz/20000) | `servo.c:5` |
| 周期 | **20ms** | — |
| 0° 脉宽 | **500μs** | `servo.c:25` `pulse=500+a*2000/180` |
| 90° 脉宽 | **1500μs** | (500+90*2000/180=1500) |
| 180° 脉宽 | **2500μs** | (500+180*2000/180=2500) |
| 上电默认角度 | **90° (中位)** | `main.c:107` `Servo_SetAngle(90)` |
| CH1比较值 (90°) | **1500** | `main.c:254` `.Pulse=1500` |
| CH2比较值 (90°) | **1500** | 同上 |

**舵机型号**: **MG996R** (模拟舵机，50Hz标准) | 工作电压: 4.8V~6.0V | 堵转电流: ~2.5A

#### 3.2.2 灯带 MOSFET PWM (TIM2_CH3, 1kHz)

| 参数 | 值 | 代码出处 |
|------|-----|---------|
| 定时器 | **TIM2** (共享, CH3) | `main.c:212` `.Instance=TIM2` |
| 通道 | **CH3=PA2** | `main.c:205-210` |
| GPIO模式 | AF_PP | `main.c:206` `.Mode=GPIO_MODE_AF_PP` |
| PWM模式 | PWM1, 高有效 | `main.c:224-226` |
| 计数频率 | **1MHz** (72MHz/72) | `main.c:213` `Prescaler=72-1` |
| 自动重载 | **ARR=999** | `main.c:215` `Period=1000-1` |
| PWM频率 | **1kHz** | `light.h:39-41` `PWM_TIM2_PRESCALER=72, PWM_TIM2_PERIOD=1000` |
| 占空比范围 | **0~100%** (比较值 0~999) | `light.c:149` `pulse=pct*1000/100` |
| MOSFET类型 | **N-MOSFET 低端开关** | 高电平导通→灯带负极接地 |
| 导通电压 | ≥3.3V (逻辑电平MOSFET, 如AO3400/IRLZ44N) | Rds(on)@Vgs=3.3V 需 <50mΩ |
| 上电默认 | 占空比 0% (灯带灭) | `main.c:225` `.Pulse=0` |

> **灯带供电**: 建议12V独立电源, MOSFET源极接GND, 漏极接灯带负极, 灯带正极接12V

### 3.3 外部中断 (传感器)

#### 3.3.1 TCRT5000 工件检测 (EXTI0)

| 参数 | 值 | 代码出处 |
|------|-----|---------|
| 引脚 | **PA0** | `sensor.c:22` `GPIO_PIN_0` |
| 中断线 | **EXTI0** | `sensor.c:28-29` `EXTI0_IRQn` |
| 触发方式 | **下降沿** (Falling) | `sensor.c:23` `GPIO_MODE_IT_FALLING` |
| 上下拉 | **上拉** (Pull-up) | `sensor.c:24` `GPIO_PULLUP` |
| 空闲电平 | 3.3V (上拉, 未遮挡) | — |
| 检测电平 | <0.5V (遮挡/反射) | 万用表验证 |
| 去抖时间 | **20ms** | `sensor.c:77` `now-last < 20 → return` |
| 中断优先级 | 2, 0 (中低优先级) | `sensor.c:28` `NVIC_SetPriority(2,0)` |

**接线**: TCRT5000模块 VCC=3.3V, GND=GND, OUT=PA0

#### 3.3.2 槽型传感器 过料计数 (EXTI4)

| 参数 | 值 | 代码出处 |
|------|-----|---------|
| 引脚 | **PA4** | `sensor.c:22` `GPIO_PIN_4` |
| 中断线 | **EXTI4** | `sensor.c:30-31` `EXTI4_IRQn` |
| 触发方式 | **下降沿** | `sensor.c:23` |
| 上下拉 | **上拉** | `sensor.c:24` |
| 去抖时间 | **20ms** | `sensor.c:81` |
| 计数类型 | 32位无符号累加 (`volatile uint32_t`) | `sensor.c:9` |
| 复位指令 | `SLOT:RESET` | `uart_parse.c:218-220` |

### 3.4 I2C总线 (BH1750)

| 参数 | 值 | 代码出处 |
|------|-----|---------|
| 实现方式 | **软件模拟 I2C** (GPIO bit-bang) | `light.c:15-18` |
| SCL引脚 | **PB10** | `light.c:15` `I2C_SCL_PIN=GPIO_PIN_10` |
| SDA引脚 | **PB11** | `light.c:16` `I2C_SDA_PIN=GPIO_PIN_11` |
| GPIO模式 | **开漏输出** (`GPIO_MODE_OUTPUT_OD`) | `light.c:55` |
| 通信速率 | **~400kHz** (Fast-mode, 软件延时 ~2.5μs) | `light.c:45` `i2c_dly(): 8 cycles` |
| SDA方向切换 | 读写前动态 `HAL_GPIO_Init` 切换 in/out | `light.c:53-62` |
| **上拉电阻** | **必须外部上拉 4.7kΩ 至 3.3V** (OD输出依赖) | — |
| 超时保护 | 5000次循环 | `light.c:20` `I2C_TIMEOUT_CYCLES=5000u` |

**挂载设备**: **GY-30 模块 (BH1750FVI)**
| 参数 | 值 | 代码出处 |
|------|-----|---------|
| I2C地址 | **0x23** (7-bit, ADDR引脚接地) | `light.c:18` `BH1750_ADDR=0x23` |
| 工作模式 | **连续高分辨率模式** (连续H-Resolution Mode) | `light.c:102` `cmd=0x10` |
| 分辨率 | **1 lx** | BH1750数据手册 |
| 测量时间 | **120ms** (HR模式) | — |
| 滤波 | **3点滑动平均** | `light.c:32-35`, `light.c:121-134` |
| 供电 | 3.3V (不可5V!) | GY-30模块内置LDO, VCC可接5V; VCC引脚接3.3V最安全 |

### 3.5 蜂鸣器

| 参数 | 值 | 代码出处 |
|------|-----|---------|
| 引脚 | **PB0** | 全部 `led_buzzer.c` |
| 类型 | **有源蜂鸣器** (直流驱动, 自带振荡源) | 代码无PWM, 仅GPIO开关 |
| 触发方式 | **低电平触发鸣叫** | `led_buzzer.c:25` `Buzzer_On: GPIO_PIN_RESET` |
| 关闭方式 | 高电平关闭 | `led_buzzer.c:26` `Buzzer_Off: GPIO_PIN_SET` |
| 上电默认 | **高电平 → 关闭** (不响) | `main.c:114` `Buzzer_Off()` |
| 驱动方式 | STM32 GPIO 直驱 (不超过20mA) 或 三极管驱动 |
| 告警模式 | 轻(200ms×1) / 普通(200ms×2) / 严重(500ms×3) 非阻塞 | `led_buzzer.c:38-52` |

### 3.6 LED指示灯

| 参数 | LED1 红 | LED2 绿 | 代码出处 |
|------|---------|---------|---------|
| 引脚 | **PA1** | **PB1** | `led_buzzer.c:20-23` |
| 接法 | 共阴(高电平点亮) | 共阴(高电平点亮) | |
| 有效电平 | 高电平(GPIO_SET) | 高电平(GPIO_SET) | |
| 限流电阻 | **220Ω~470Ω** (接3.3V, ~5~10mA) | 同左 | |
| 上电默认 | 熄灭(低电平) | 熄灭(低电平) | `main.c:114` |
| 待机状态 | 灭 | 常亮 | |

---

## 四、电平与逻辑规范

### 4.1 输出类外设

| 外设 | 引脚 | 导通条件 | 截止条件 | 上电默认输出 |
|------|------|---------|---------|------------|
| LED1 红 | PA1 | GPIO_SET (+3.3V) | GPIO_RESET (0V) | RESET (灭) |
| LED2 绿 | PB1 | GPIO_SET (+3.3V) | GPIO_RESET (0V) | RESET (灭) |
| 蜂鸣器 | PB0 | GPIO_RESET (0V) ⚠️ | GPIO_SET (+3.3V) | SET (关) |
| MOSFET灯带 | PA2 | PWM高电平占空比 | PWM低电平(0V) | 0%占空比(灭) |
| 舵机1 | PB6 | PWM脉宽500~2500μs | (持续PWM) | 1500μs(中位) |
| 舵机2 | PB7 | PWM脉宽500~2500μs | (持续PWM) | 1500μs(中位) |

### 4.2 输入类外设

| 外设 | 引脚 | 空闲电平 | 触发条件 | 上下拉 |
|------|------|---------|---------|--------|
| TCRT5000 | PA0 | 3.3V (无反射) | 下降至<0.5V (反射检测到物体) | 内部上拉 |
| 槽型传感器 | PA4 | 3.3V (无遮挡) | 下降至<0.5V (物体通过) | 内部上拉 |
| BH1750 SDA | PB11 | 3.3V (OD高阻) | 从机应答时拉低 | **外部4.7kΩ上拉** |

### 4.3 供电网络要求

| 网络 | 电压 | 电流估算 | 去耦 | 说明 |
|------|------|---------|------|------|
| **VDD_MCU** | 3.3V ±5% | ~50mA + 外设 | 0.1μF×4 + 4.7μF×2 | STM32核心+GPIO |
| **VDD_SERVO** | 5~6V | 峰值 ~5A (双舵机堵转) | 470μF电解+0.1μF | **必须独立供电** |
| **VDD_LIGHT** | 12V | ~2A (灯带) | 100μF电解 | MOSFET源极接此GND |
| **VDD_SENSOR** | 3.3V | ~20mA | 0.1μF | TCRT5000/槽型/BH1750 |
| **共地** | — | — | — | **所有GND网络必须单点共地** |

> ⚠️ **舵机电源**: MG996R堵转电流~2.5A/个，双舵机峰值5A，**禁止从STM32的3.3V取电**，必须独立5V/3A以上电源模块。

---

## 五、接口定义建议

所有外设端子推荐使用**XH2.54 2.54mm间距接插件**，标注引脚顺序：

### 5.1 串口通信 (3-Pin XH2.54)
```
Pin1: GND  (黑) ──── RK3588 GND
Pin2: RX   (白) ──── RK3588 TX  (交叉!)
Pin3: TX   (绿) ──── RK3588 RX  (交叉!)
```

### 5.2 舵机 (3-Pin ×2, KF2510-3P 防反插)
```
 舵机1:          舵机2:
 Pin1: GND (棕)  Pin1: GND
 Pin2: VCC (红)  Pin2: VCC  (5~6V独立)
 Pin3: PB6 (橙)  Pin3: PB7
```

### 5.3 MOSFET灯带 (2-Pin 螺钉端子 KF301-2P)
```
Pin1: LED+  ──→ 灯带正极 (12V)
Pin2: LED-  ──→ 灯带负极 (接MOSFET漏极D)
MOSFET源极S接GND, 栅极G接PA2 (串100Ω电阻)
```

### 5.4 TCRT5000 (4-Pin XH2.54 或直接焊模块)
```
Pin1: VCC (3.3V)
Pin2: GND
Pin3: OUT ──→ PA0
Pin4: NC  (模块上有使能/模拟输出, 不接)
```

### 5.5 槽型传感器 (3-Pin XH2.54)
```
Pin1: VCC (3.3V/5V 视型号, 推荐3.3V)
Pin2: GND
Pin3: OUT ──→ PA4
```

### 5.6 BH1750/GY-30 (4-Pin XH2.54)
```
Pin1: VCC (3.3V)
Pin2: GND
Pin3: SCL ──→ PB10 + 外部4.7kΩ上拉到3.3V
Pin4: SDA ──→ PB11 + 外部4.7kΩ上拉到3.3V
```

### 5.7 蜂鸣器 (2-Pin XH2.54)
```
Pin1: +  ──→ 3.3V (或通过三极管驱动)
Pin2: -  ──→ PB0  (低电平触发)
```
> 若蜂鸣器电流>20mA, 需加NPN三极管(S8050)驱动: PB0→1kΩ→B, E→GND, C→蜂鸣器负, 蜂鸣器正→3.3V

### 5.8 LED指示灯 (2-Pin ×2, 可板载贴片)
```
LED1红: 阳极→3.3V, 阴极→PA1 (通过220Ω限流)
LED2绿: 阳极→3.3V, 阴极→PB1 (通过220Ω限流)
```

---

## 六、设计注意事项 (从代码逻辑反推)

### 6.1 电源完整性
1. **舵机必须独立供电**: 双MG996R 峰值5A, `servo.c` 中PWM启动无电流保护, 舵机堵转时瞬间大电流会拉低3.3V导致STM32复位 → 舵机电源使用独立DC-DC (5V/3A) 并与MCU电源隔离
2. **灯带12V独立**: `light.c` MOSFET控制12V灯带, 12V网络与3.3V/5V网络需物理分区, 避免大电流串扰
3. **所有地必须共地**: `main.c:178` USART1 通信要求RK3588与STM32共GND, 多电源系统需单点星形接地

### 6.2 I2C可靠性
4. **外部上拉电阻必须焊接**: `light.c:53-62` 软件I2C通过动态切换OD模式驱动SDA, **无外部上拉则总线永远无法输出高电平** → PB10/PB11各接4.7kΩ至3.3V
5. **SDA/SCL走线尽量短** (<10cm), 远离PWM高频信号线(TIM4_CH1/CH2, TIM2_CH3)

### 6.3 中断信号完整性
6. **TCRT5000/槽型传感器**: 外部中断线(PA0/PA4)走线远离MOSFET灯带大电流走线, 建议加0.1μF滤波电容对GND, 防止PWM干扰导致误触发
7. **去抖验证**: `sensor.c:77-83` 软件去抖20ms, 若机械振动导致传感器反复跳变, 可增加RC低通滤波(R=1kΩ, C=0.1μF ≈ 100μs)

### 6.4 调试接口
8. **保留SWD接口**: PA13(SWDIO)/PA14(SWCLK) 必须引至排针, 焊接4-Pin 2.54mm排针(3.3V/GND/SWDIO/SWCLK), 用于现场烧录与调试
9. **BOOT0跳线**: 预留BOOT0的2-Pin跳线帽(GND ←→ BOOT0), 正常短接GND, 串口烧录时接3.3V

### 6.5 信号走线
10. **USART1交叉连接**: 务必标注 "RK3588 TX → PA10", 电赛现场接反是最高频故障
11. **PWM信号线** (PB6/PB7/PA2) 与**中断信号线** (PA0/PA4) 保持 >5mm 间距, 避免串扰
12. **MOSFET栅极**: PA2到MOSFET栅极串联100Ω电阻抑制振铃, 栅-源极间并联10kΩ下拉电阻确保上电瞬间关断

---

## 七、BOM物料建议清单

| # | 物料 | 规格 | 数量 | 用途 |
|---|------|------|:---:|------|
| 1 | STM32F103C8T6 | LQFP-48 | 1 | 主控 |
| 2 | 8MHz晶振 | 3225/49S | 1 | HSE |
| 3 | PCB板 | 双面板 10×10cm | 1 | 底板 |
| 4 | XH2.54接插件 | 2P/3P/4P | 10+ | 所有外设接口 |
| 5 | 4.7kΩ 0805电阻 | ±5% | 2 | I2C上拉 |
| 6 | 220Ω 0805电阻 | ±5% | 2 | LED限流 |
| 7 | 10kΩ 0805电阻 | ±5% | 5 | BOOT0下拉/NRST上拉/MOSFET栅极下拉 |
| 8 | 100Ω 0805电阻 | ±5% | 1 | MOSFET栅极 |
| 9 | 0.1μF 0805电容 | 50V | 10 | 去耦 |
| 10 | 4.7μF 0805电容 | 16V | 2 | 电源滤波 |
| 11 | 470μF 电解电容 | 16V | 1 | 舵机电源 |
| 12 | 100μF 电解电容 | 25V | 1 | 灯带电源 |
| 13 | N-MOSFET | AO3400/IRLZ44N | 1 | 灯带开关 |
| 14 | 2-Pin螺钉端子 KF301 | 5.08mm | 1 | 灯带接线 |
| 15 | 4-Pin排针 2.54mm | 直插 | 1 | SWD调试 |
| 16 | 2-Pin排针+跳线帽 | 2.54mm | 1 | BOOT0 |
| 17 | S8050 NPN三极管 | TO-92 | 1 | 蜂鸣器驱动(若大电流) |
| 18 | 1kΩ 0805电阻 | ±5% | 1 | 蜂鸣器三极管基极(若使用) |

---

> **文档版本**: v1.0 | **代码依据**: `mcu_firmware/stm32f103c8t6/Src/` 全部6个源文件 + `Inc/` 全部7个头文件
