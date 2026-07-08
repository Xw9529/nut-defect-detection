// 【修复P1-2】完成 libgpiod 1.x C API 真实实现，补全 GPIO 硬件控制
//   - 基于 libgpiod 1.x C API (gpiod.h)，RK3588 内核 gpiochip 子系统
//   - 所有实现用 RK3588_PLATFORM 包裹，x86 模式编译为空实现
//   - 完整错误处理 + 日志输出 + 析构自动释放

#include "gpio_control_real.h"
#include <cstdio>
#include <cstring>
#include <QtGlobal>

#if defined(RK3588_PLATFORM)
#ifdef __aarch64__
extern "C" {
#include <gpiod.h>
}
#endif

RealGpioControl& RealGpioControl::instance() {
    static RealGpioControl inst;
    return inst;
}

// ---- 构造函数：成员已通过类内初始化器设为 nullptr/false ----
// ---- 析构函数调用 release() 确保资源释放 ----

// ---- 打开 GPIO 芯片 ----
static gpiod_chip* openChip(const char* path) {
    gpiod_chip* chip = gpiod_chip_open(path);
    if (!chip) {
        fprintf(stderr, "[GPIO-libgpiod] 打开芯片 %s 失败\n", path);
    }
    return chip;
}

// ---- 申请输出引脚 ----
static gpiod_line* requestOutput(gpiod_chip* chip, unsigned int offset,
                                  const char* consumer, int default_val) {
    if (!chip) return nullptr;
    gpiod_line* line = gpiod_chip_get_line(chip, offset);
    if (!line) {
        fprintf(stderr, "[GPIO-libgpiod] 获取引脚 line%u 失败\n", offset);
        return nullptr;
    }
    int ret = gpiod_line_request_output(line, consumer, default_val);
    if (ret < 0) {
        fprintf(stderr, "[GPIO-libgpiod] 申请引脚 line%u 输出失败, ret=%d\n", offset, ret);
        return nullptr;
    }
    return line;
}

bool RealGpioControl::init(int beepPin, int redLedPin, int greenLedPin) {
#ifdef __aarch64__
    if (inited_) {
        fprintf(stderr, "[GPIO-libgpiod] 已初始化，跳过重复 init\n");
        return true;
    }

    // 芯片路径：RK3588 通常 gpiochip4 对应 GPIO4 bank
    // 可通过 ls /dev/gpiochip* 确认，默认尝试 gpiochip4
    const char* chipPath = "/dev/gpiochip4";
    chip_ = openChip(chipPath);
    if (!chip_) {
        // 回退尝试 gpiochip0
        chipPath = "/dev/gpiochip0";
        chip_ = openChip(chipPath);
    }
    if (!chip_) {
        fprintf(stderr, "[GPIO-libgpiod] 无法打开任何 GPIO 芯片，请检查 /dev/gpiochip*\n");
        return false;
    }

    // 参数引脚号映射：beepPin/redLedPin/greenLedPin 作为 GPIOD line offset 直接使用
    // 默认值：beep=136(GPIO4_B0), red=137(GPIO4_B1), green=138(GPIO4_B2)
    beepLine_   = requestOutput((gpiod_chip*)chip_, (unsigned int)beepPin,   "defect-beep",  0);
    redLine_    = requestOutput((gpiod_chip*)chip_, (unsigned int)redLedPin,  "defect-red",   0);
    greenLine_  = requestOutput((gpiod_chip*)chip_, (unsigned int)greenLedPin,"defect-green", 1);

    if (!greenLine_) {
        fprintf(stderr, "[GPIO-libgpiod] 关键引脚初始化失败，GPIO 控制不可用\n");
        release();
        return false;
    }

    inited_ = true;
    printf("[GPIO-libgpiod] 初始化成功 chip=%s beep=%d red=%d green=%d\n",
           chipPath, beepPin, redLedPin, greenLedPin);
    return true;
#else
    Q_UNUSED(beepPin); Q_UNUSED(redLedPin); Q_UNUSED(greenLedPin);
    inited_ = true;
    return true;
#endif
}

void RealGpioControl::release() {
#ifdef __aarch64__
    auto releaseLine = [](void** linePtr) {
        if (*linePtr) {
            gpiod_line_release((gpiod_line*)*linePtr);
            *linePtr = nullptr;
        }
    };
    releaseLine(&beepLine_);
    releaseLine(&redLine_);
    releaseLine(&greenLine_);

    if (chip_) {
        gpiod_chip_close((gpiod_chip*)chip_);
        chip_ = nullptr;
    }
#endif
    inited_ = false;
    alarmOn_ = false;
}

void RealGpioControl::setBeep(bool on) {
#ifdef __aarch64__
    if (beepLine_) {
        int ret = gpiod_line_set_value((gpiod_line*)beepLine_, on ? 1 : 0);
        if (ret < 0) fprintf(stderr, "[GPIO-libgpiod] setBeep 失败, ret=%d\n", ret);
    }
#else
    Q_UNUSED(on);
#endif
}

void RealGpioControl::setRedLed(bool on) {
#ifdef __aarch64__
    if (redLine_) {
        int ret = gpiod_line_set_value((gpiod_line*)redLine_, on ? 1 : 0);
        if (ret < 0) fprintf(stderr, "[GPIO-libgpiod] setRedLed 失败, ret=%d\n", ret);
    }
#else
    Q_UNUSED(on);
#endif
}

void RealGpioControl::setGreenLed(bool on) {
#ifdef __aarch64__
    if (greenLine_) {
        int ret = gpiod_line_set_value((gpiod_line*)greenLine_, on ? 1 : 0);
        if (ret < 0) fprintf(stderr, "[GPIO-libgpiod] setGreenLed 失败, ret=%d\n", ret);
    }
#else
    Q_UNUSED(on);
#endif
}

void RealGpioControl::triggerAlarm(DefectLevel level) {
    if (!inited_) return;
    alarmOn_ = true;
    setGreenLed(false);
    switch (level) {
    case DefectLevel::LIGHT:   setRedLed(true);  break;
    case DefectLevel::NORMAL:  setRedLed(true);  setBeep(true); break;
    case DefectLevel::SERIOUS: setRedLed(true);  setBeep(true); break;
    }
}

void RealGpioControl::stopAlarm() {
    if (!inited_) return;
    alarmOn_ = false;
    setRedLed(false);
    setBeep(false);
    setGreenLed(true);
}

#else  // !defined(RK3588_PLATFORM)
// ====== 非 RK3588 平台：空实现，保证编译通过 ======
RealGpioControl& RealGpioControl::instance() {
    static RealGpioControl inst;
    return inst;
}
bool   RealGpioControl::init(int, int, int)        { return true; }
void   RealGpioControl::release()                   {}
void   RealGpioControl::setBeep(bool)               {}
void   RealGpioControl::setRedLed(bool)             {}
void   RealGpioControl::setGreenLed(bool)           {}
void   RealGpioControl::triggerAlarm(DefectLevel)   {}
void   RealGpioControl::stopAlarm()                 {}
#endif // RK3588_PLATFORM
