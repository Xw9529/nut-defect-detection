#include "gpio_control.h"
#include <QFile>
#include <QTextStream>
#include <QTimer>
#include <QDebug>

#ifdef __aarch64__
#define GPIO_SYSFS_PATH "/sys/class/gpio"
#endif

GPIOControl& GPIOControl::instance() {
    static GPIOControl inst;
    return inst;
}

GPIOControl::GPIOControl(QObject *parent) : QObject(parent) {}

GPIOControl::~GPIOControl() {
    release();
}

bool GPIOControl::init(int beepPin, int redLedPin, int greenLedPin) {
#ifdef __aarch64__
    beepPin_ = beepPin;
    redLedPin_ = redLedPin;
    greenLedPin_ = greenLedPin;

    // 导出所有引脚
    if (!exportPin(beepPin_)) return false;
    if (!exportPin(redLedPin_)) return false;
    if (!exportPin(greenLedPin_)) return false;

    // 设置为输出
    if (!setDirection(beepPin_, true)) return false;
    if (!setDirection(redLedPin_, true)) return false;
    if (!setDirection(greenLedPin_, true)) return false;

    // 初始状态：绿灯亮，红灯灭，蜂鸣器关
    setGreenLed(true);
    setRedLed(false);
    setBeep(false);

    inited_ = true;
    qDebug() << "[GPIO] 初始化成功，引脚：蜂鸣器" << beepPin << "红灯" << redLedPin << "绿灯" << greenLedPin;
    return true;
#else
    // x86模拟模式
    Q_UNUSED(beepPin)
    Q_UNUSED(redLedPin)
    Q_UNUSED(greenLedPin)
    inited_ = true;
    qDebug() << "[GPIO] x86模拟模式初始化成功";
    return true;
#endif
}

void GPIOControl::release() {
#ifdef __aarch64__
    if (!inited_) return;

    // 取消导出（每个引脚独立写入，内核要求单次write一个GPIO号）
    for (int pin : {beepPin_, redLedPin_, greenLedPin_}) {
        if (pin > 0) {
            QFile f(QString(GPIO_SYSFS_PATH) + "/unexport");
            if (f.open(QIODevice::WriteOnly)) {
                f.write(QByteArray::number(pin));
                f.close();
            }
        }
    }

    inited_ = false;
    qDebug() << "[GPIO] 资源已释放";
#else
    inited_ = false;
#endif
}

bool GPIOControl::exportPin(int pin) {
#ifdef __aarch64__
    QFile file(QString(GPIO_SYSFS_PATH) + "/export");
    if (!file.open(QIODevice::WriteOnly)) {
        qCritical() << "[GPIO] 导出引脚" << pin << "失败：无法打开export文件";
        return false;
    }
    QTextStream out(&file);
    out << pin;
    file.close();
    return true;
#else
    Q_UNUSED(pin)
    return true;
#endif
}

bool GPIOControl::setDirection(int pin, bool isOutput) {
#ifdef __aarch64__
// [FIX] 原 QString(...) + "...".arg(pin) 因运算符优先级导致 .arg() 仅作用于字面量，
//       改为括号包裹整个拼接表达式后再调用 .arg()，确保 %1 被正确替换。
    QFile file((QString(GPIO_SYSFS_PATH) + "/gpio%1/direction").arg(pin));
    if (!file.open(QIODevice::WriteOnly)) {
        qCritical() << "[GPIO] 设置引脚" << pin << "方向失败";
        return false;
    }
    QTextStream out(&file);
    out << (isOutput ? "out" : "in");
    file.close();
    return true;
#else
    Q_UNUSED(pin)
    Q_UNUSED(isOutput)
    return true;
#endif
}

bool GPIOControl::setValue(int pin, bool high) {
    // [FIX] 在函数入口处 Q_UNUSED，消除跨平台编译时 unused parameter 警告。
    Q_UNUSED(pin)
    Q_UNUSED(high)
#ifdef __aarch64__
    if (!inited_) return false;
// [FIX] 同上：括号包裹拼接表达式后再 .arg()。
    QFile file((QString(GPIO_SYSFS_PATH) + "/gpio%1/value").arg(pin));
    if (!file.open(QIODevice::WriteOnly)) {
        return false;
    }
    QTextStream out(&file);
    out << (high ? "1" : "0");
    file.close();
    return true;
#else
    Q_UNUSED(pin)
    Q_UNUSED(high)
    return true;
#endif
}

void GPIOControl::setBeep(bool on) {
    setValue(beepPin_, on);
}

void GPIOControl::setRedLed(bool on) {
    setValue(redLedPin_, on);
}

void GPIOControl::setGreenLed(bool on) {
    setValue(greenLedPin_, on);
}

void GPIOControl::triggerAlarm(DefectLevel level) {
    if (!inited_) return;
    alarmOn_ = true;

    setGreenLed(false);

    switch (level) {
        case DefectLevel::LIGHT:
            // 轻微：红灯慢闪，蜂鸣器不响
            setRedLed(true);
            // [Fix H-11] 传入this作为receiver上下文: 对象销毁时Qt自动断开单次定时器
            QTimer::singleShot(200, this, [this]() { setRedLed(false); });
            break;
        case DefectLevel::NORMAL:
            // 一般：红灯快闪，蜂鸣器短响
            setRedLed(true);
            setBeep(true);
            QTimer::singleShot(100, this, [this]() {
                setRedLed(false);
                setBeep(false);
            });
            break;
        case DefectLevel::SERIOUS:
            // 严重：红灯常亮，蜂鸣器长响
            setRedLed(true);
            setBeep(true);
            // 3秒后自动停止
            QTimer::singleShot(3000, this, [this]() { stopAlarm(); });
            break;
    }
}

void GPIOControl::stopAlarm() {
    if (!inited_) return;
    alarmOn_ = false;
    setRedLed(false);
    setBeep(false);
    setGreenLed(true);
}