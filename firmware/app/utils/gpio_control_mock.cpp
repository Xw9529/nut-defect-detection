#include "gpio_control_mock.h"
#include <QDebug>

MockGpioControl& MockGpioControl::instance() {
    static MockGpioControl inst;
    return inst;
}

MockGpioControl::MockGpioControl(QObject *parent) : QObject(parent) {}

bool MockGpioControl::init(int beepPin, int redLedPin, int greenLedPin) {
    inited_ = true;
    qDebug() << "[GPIO Mock] 初始化成功  蜂鸣器:" << beepPin
             << "红灯:" << redLedPin << "绿灯:" << greenLedPin;
    return true;
}

void MockGpioControl::release() {
    inited_ = false;
    qDebug() << "[GPIO Mock] 资源已释放";
}

void MockGpioControl::setBeep(bool on)    { qDebug() << "[GPIO Mock] 蜂鸣器:" << (on?"ON":"OFF"); }
void MockGpioControl::setRedLed(bool on)  { qDebug() << "[GPIO Mock] 红灯:"   << (on?"ON":"OFF"); }
void MockGpioControl::setGreenLed(bool on){ qDebug() << "[GPIO Mock] 绿灯:"   << (on?"ON":"OFF"); }

void MockGpioControl::triggerAlarm(DefectLevel level) {
    const char* lvl[] = {"LIGHT","NORMAL","SERIOUS"};
    qDebug() << "[GPIO Mock] 触发告警, 等级:" << lvl[(int)level];
}
void MockGpioControl::stopAlarm() {
    qDebug() << "[GPIO Mock] 停止告警";
}
