#ifndef GPIO_CONTROL_MOCK_H
#define GPIO_CONTROL_MOCK_H

#include <QObject>
#include "gpio_interface.h"

// x86 Mock GPIO：所有操作日志输出，不操作真实硬件
class MockGpioControl : public QObject, public GpioInterface {
    Q_OBJECT
public:
    static MockGpioControl& instance();

    bool init(int beepPin = 136, int redLedPin = 137, int greenLedPin = 138) override;
    void release() override;
    void setBeep(bool on)     override;
    void setRedLed(bool on)   override;
    void setGreenLed(bool on) override;
    void triggerAlarm(DefectLevel level) override;
    void stopAlarm() override;
    bool isInited() const override { return inited_; }

private:
    MockGpioControl(QObject *parent = nullptr);
    bool inited_ = false;
};

#endif // GPIO_CONTROL_MOCK_H
