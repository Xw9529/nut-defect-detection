#ifndef GPIO_CONTROL_REAL_H
#define GPIO_CONTROL_REAL_H

#include "gpio_interface.h"

// ARM libgpiod 硬件实现（目标板内核 ≥5.10 + libgpiod）
// 替代已废弃的 sysfs GPIO 接口，线程安全
//
// 使用方法：在 main.cpp 中用 RealGpioControl 替换 GPIOControl::instance()
//          ifdef __aarch64__ → RealGpioControl, else → MockGpioControl
//
// 依赖：apt install libgpiod-dev
// 链接：LIBS += -lgpiod
class RealGpioControl : public GpioInterface {
public:
    static RealGpioControl& instance();

    bool init(int beepPin = 136, int redLedPin = 137, int greenLedPin = 138) override;
    void release() override;

    void setBeep(bool on)     override;
    void setRedLed(bool on)   override;
    void setGreenLed(bool on) override;

    void triggerAlarm(DefectLevel level) override;
    void stopAlarm() override;

    bool isInited() const override { return inited_; }

private:
    RealGpioControl()  = default;
    ~RealGpioControl() { release(); }

    void* chip_       = nullptr;  // struct gpiod_chip*
    void* beepLine_   = nullptr;  // struct gpiod_line*
    void* redLine_    = nullptr;
    void* greenLine_  = nullptr;
    bool  inited_     = false;
    bool  alarmOn_    = false;
};

#endif // GPIO_CONTROL_REAL_H
