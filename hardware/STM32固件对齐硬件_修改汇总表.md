# STM32固件对齐硬件接线 — 修改汇总表

> 日期: 2026-06-29 | 基准: 最终确认硬件接线表

## 修改文件清单

| # | 文件 | 状态 | 修改行数(估) | 核心变更 |
|---|------|------|:---:|---------|
| 1 | `Inc/led_buzzer.h` | 已改写 | ~58→58 | 引脚注释: PA1=LED1红(高), PB1=LED2绿(高), PB0=蜂鸣器(低) |
| 2 | `Src/led_buzzer.c` | 已改写 | ~158→157 | 全部GPIO引脚+电平反转; 蜂鸣器PB0低有效; LED高有效 |
| 3 | `Inc/servo.h` | 已改写 | ~7→12 | TIM2→TIM4, PB6/CH1+PB7/CH2 |
| 4 | `Src/servo.c` | 已改写 | ~13→27 | htim2→htim4, 双通道CH1+CH2同步; PA0→PB6, PA1→PB7 |
| 5 | `Inc/sensor.h` | 已改写 | ~23→23 | TCRT5000 PA3→PA0, EXTI3→EXTI0 |
| 6 | `Src/sensor.c` | 已改写 | ~89→89 | 全部PA3→PA0, GPIO_PIN_3→GPIO_PIN_0, EXTI3_IRQn→EXTI0_IRQn, irq3→irq0 |
| 7 | `Inc/light.h` | 已改写 | ~48→42 | 四路MOSFET→单路PA2/TIM2_CH3; TIM3宏→TIM2宏 |
| 8 | `Src/light.c` | 已改写 | ~269→175 | 移除TIM3全部代码; PA2/TIM2_CH3 PWM单路; 移除MOSFET_SetIO/MOSFET_AllOff; 保留BH1750完整逻辑 |
| 9 | `Inc/main.h` | 已改写 | ~14→20 | 新增`extern TIM_HandleTypeDef htim4`; 新增`MX_TIM4_Init()` |
| 10 | `Src/main.c` | 已改写 | ~209→230 | MX_GPIO: PA1/PB1/PB0新引脚+电平; MX_TIM2: 新增CH3(PA2 PWM); 新增MX_TIM4: PB6/CH1+PB7/CH2舵机; 声明htim4 |
| 11 | `Src/uart_parse.c` | 已修改 | ~11行 | MOSFET指令精简: MOS:1/MOS:2→单路; MOS:3/4→兼容no-op; MOS:ALL:OFF→MOSFET_Off() |
| 12 | `config/peripheral_config.ini` | 已修改 | +4行注释 | 添加ttyS4/ttyS9切换说明 |

## 引脚迁移对照表

| 外设 | 旧引脚 | 旧资源 | 新引脚 | 新资源 | 驱动文件 |
|------|--------|--------|--------|--------|---------|
| 蜂鸣器 | PB13 | GPIO Out | **PB0** | GPIO Out(低有效) | led_buzzer.c |
| LED1红 | PA1 | GPIO Out(低有效) | **PA1** | GPIO Out(高有效) | led_buzzer.c |
| LED2绿 | PB12 | GPIO Out(低有效) | **PB1** | GPIO Out(高有效) | led_buzzer.c |
| 舵机1 | PA0 | TIM2_CH1 | **PB6** | TIM4_CH1 | servo.c |
| 舵机2 | PA1 | TIM2_CH2 | **PB7** | TIM4_CH2 | servo.c |
| TCRT5000 | PA3 | EXTI3 | **PA0** | EXTI0 | sensor.c |
| 槽型传感器 | PA4 | EXTI4 | PA4 | EXTI4 (不变) | sensor.c |
| MOSFET灯带 | PA6 | TIM3_CH1 | **PA2** | TIM2_CH3 | light.c |
| BH1750 SCL | PB10 | SW I2C | PB10 | SW I2C (不变) | light.c |
| BH1750 SDA | PB11 | SW I2C | PB11 | SW I2C (不变) | light.c |
| USART1 TX | PA9 | AF_PP | PA9 | AF_PP (不变) | main.c |
| USART1 RX | PA10 | Input | PA10 | Input (不变) | main.c |

## 资源释放清单

| 释放的资源 | 说明 |
|-----------|------|
| TIM3 全部 | 原用于灯带PWM+MOSFET四路, 现全部移除 |
| PB5 | 原MOSFET CH3, 现空闲 |
| PB12 | 原LED2绿, 现空闲 |
| PB13 | 原蜂鸣器, 现空闲 |
| PA3 | 原TCRT5000, 现空闲 |
| PA6 | 原TIM3_CH1灯带PWM, 现空闲 |
| PA0 | 原舵机1, 释放给TCRT5000传感器 |

## 串口协议兼容性

| 指令 | 兼容状态 | 说明 |
|------|---------|------|
| LED:1:ON/OFF | ✅ 完全兼容 | LED1红 PA1 高电平 |
| LED:2:ON/OFF | ✅ 完全兼容 | LED2绿 PB1 高电平 |
| BUZZER:ON/OFF | ✅ 完全兼容 | PB0 低电平(ON语义不变) |
| BUZZER:PATTERN:<lvl> | ✅ 完全兼容 | 非阻塞状态机保持不变 |
| SERVO:<angle> | ✅ 完全兼容 | 双舵机同步同角度 |
| LIGHT:SET:<pct> | ✅ 完全兼容 | 单路PA2 PWM |
| LIGHT:AUTO/OFF | ✅ 完全兼容 | 自动调光逻辑不变 |
| MOS:1:<pct> | ✅ 兼容 | 控制单路PA2 |
| MOS:2:<pct> | ✅ 兼容 | 同MOS:1, 兼容旧指令 |
| MOS:3/4:ON/OFF | ⚠️ 兼容(no-op) | CH3/4已迁移, 指令保留不发 |
| MOS:ALL:OFF | ✅ 兼容 | 映射到MOSFET_Off() |
| SENSOR:GET | ✅ 完全兼容 | lux/brightness/slot_count |
| SELFTEST | ✅ 完全兼容 | BH1750+传感器+灯带 |

## 编译注意事项

使用 STM32CubeIDE 生成工程时:
1. **Timer**: 需要启用 TIM2 (CH3 PWM) 和 TIM4 (CH1+CH2 PWM)
2. **NVIC**: 需要启用 EXTI0 和 EXTI4 中断
3. **GPIO**: PA0/PA4 配置为上拉输入+下降沿中断
4. **时钟**: APB1 时钟使能 TIM2/TIM4/USART1; APB2 时钟使能 GPIOA/GPIOB
5. **不启用**: TIM3 (已释放)
