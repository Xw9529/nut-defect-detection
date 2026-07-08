#ifndef GPIO_INTERFACE_H
#define GPIO_INTERFACE_H

// =====================================================================
// gpio_interface.h — GPIO 声光告警抽象接口（Layer 2 纯业务层，无Q_OBJECT）
//
// 本文件仅包含纯虚接口定义 + enum_types.h（零STL依赖）。
// Q_OBJECT 头文件可安全 #include 本文件，不会引入任何 moc 无法解析的类型。
// =====================================================================

#include "common/enum_types.h"

// GPIO 声光告警抽象接口（Mock / libgpiod 统一）
class GpioInterface {
public:
    virtual ~GpioInterface() = default;

    virtual bool init(int beepPin = 136, int redLedPin = 137, int greenLedPin = 138) = 0;
    virtual void release() = 0;

    virtual void setBeep(bool on)     = 0;
    virtual void setRedLed(bool on)   = 0;
    virtual void setGreenLed(bool on) = 0;

    virtual void triggerAlarm(DefectLevel level) = 0;
    virtual void stopAlarm() = 0;

    virtual bool isInited() const = 0;
};

#endif // GPIO_INTERFACE_H
