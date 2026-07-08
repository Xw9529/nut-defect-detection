#ifndef GPIO_CONTROL_H
#define GPIO_CONTROL_H

#include <QObject>
#include <QString>
#include "gpio_interface.h"

// GPIO 声光告警控制器（ARM: sysfs/libgpiod  |  x86: Mock无操作）
// 继承 GpioInterface 统一接口，平台宏控制内部实现
class GPIOControl : public QObject, public GpioInterface {
    Q_OBJECT
public:
    static GPIOControl& instance();

    bool init(int beepPin = 136, int redLedPin = 137, int greenLedPin = 138) override;
    void release() override;

    void setBeep(bool on)     override;
    void setRedLed(bool on)   override;
    void setGreenLed(bool on) override;

    void triggerAlarm(DefectLevel level) override;
    void stopAlarm() override;

    bool isInited() const override { return inited_; }

private:
    GPIOControl(QObject *parent = nullptr);
    ~GPIOControl() override;

    bool exportPin(int pin);
    bool setDirection(int pin, bool isOutput);
    bool setValue(int pin, bool high);

    int  beepPin_     = -1;
    int  redLedPin_   = -1;
    int  greenLedPin_ = -1;
    bool inited_      = false;
    bool alarmOn_     = false;
};

#endif // GPIO_CONTROL_H
