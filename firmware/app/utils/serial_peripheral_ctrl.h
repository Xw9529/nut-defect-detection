#ifndef SERIAL_PERIPHERAL_CTRL_H
#define SERIAL_PERIPHERAL_CTRL_H

#include <QObject>
#include <QMutex>
#include <QByteArray>
#include "gpio_interface.h"

// =====================================================================
// RK3588 + STM32 异构协控方案 — 串口外设控制器 (POSIX原生串口)
//
// 架构: RK3588(Qt Host) ─RS232(/dev/ttyS9)─> STM32(协处理器) ─GPIO─> LED/Buzzer/舵机
//
// 【2026-07-03 重构】移除 QSerialPort，改用 POSIX open()/read()/write() +
//   tcsetattr() 直接操作串口设备。QSerialPort 在 Linux 下会尝试在 /var/lock
//   创建 UUCP 锁文件(LCK..ttyS9)，权限不足时 open() 报 "Permission error
//   while locking the device"。POSIX 原生串口不创建任何锁文件，从根源解决。
//
// 协议: 行式文本指令，换行符结束
//   LED:<通道号>:<ON/OFF>:<校验和>      例: LED:1:ON:a3
//   SERVO:<角度>:<校验和>               例: SERVO:90:f1
//   BUZZER:<ON/OFF>:<校验和>            例: BUZZER:ON:4b
// 新增 XOR 校验和，工业环境抗干扰
//
// 【P1-12修复】QSocketNotifier 替代 readyRead 信号实时解析STM32主动上报
// =====================================================================

class QTimer;
class QSocketNotifier;

class SerialPeripheralCtrl : public QObject, public GpioInterface {
    Q_OBJECT
public:
    static SerialPeripheralCtrl& instance();

    // ---- GpioInterface 实现 ----
    bool init(int beepPin = 136, int redLedPin = 137, int greenLedPin = 138) override;
    void release() override;

    void setBeep(bool on)     override;
    void setRedLed(bool on)   override;
    void setGreenLed(bool on) override;

    void triggerAlarm(DefectLevel level) override;
    void stopAlarm() override;

    // 舵机角度控制(0~180度)
    void setServoAngle(int angle);
    // 分级剔除: 0=不剔除,1=普通→舵机2,2=严重→舵机1
    void rejectByLevel(int level);
    // MOSFET四路控制
    bool setMosfetPWM(int ch, int percent);
    bool setMosfetIO(int ch, bool on);
    bool setMosfetAllOff();
    // 灯带控制
    bool setLightManual(int percent);
    bool setLightAuto();
    bool setLightOff();
    // 【P0-06修复】传感器查询 — 异步非阻塞(返回缓存值)
    bool getSensorData(float &outLux, int &outBright, int &outSlotCount);
    bool resetSlotCount();
    // 自检
    bool runSelfTest(QString &result);
    // 【竞赛加分1.5】分级蜂鸣告警(0=正常绿灯闪,1=短鸣2次,2=急促长鸣)
    bool triggerBuzzerPattern(int level);

    bool isInited() const override { return inited_; }

    /* P0-1: STM32在线状态 + 硬件复位 */
    bool isStmOnline() const { return stmOnline_; }
    void resetStm32();  /* 通过GPIO拉低STM32 RST引脚硬件复位 */

    /* P0-2: 查询急停状态 + 复位连续剔除 */
    bool isEmergencyStopActive();
    bool resetRejectLock();

    /* 修复P0-8：急停状态缓存（由parseResponse异步更新） */
    bool m_emergencyActive = false;

signals:
    /* 【P1-12修复】STM32主动上报工件到位信号 */
    void workpieceReady();

    /* P0-1: STM32在线状态变化 */
    void stm32OnlineChanged(bool online);
    /* P0-1: 通信异常告警(连续重试失败) */
    void commError(const QString& msg);
    /* P0-2: 外设安全告警(急停/锁定) */
    void safetyAlert(const QString& msg);

private slots:
    void tryReconnect();
    void checkHeartbeat();     /* P0-1: 心跳超时检测 */
    void onCmdTimeout();       /* P0-1: 命令超时重传 */
    void onSerialReadable();   /* 【POSIX串口】QSocketNotifier 可读回调 */

private:
    SerialPeripheralCtrl(QObject *parent = nullptr);
    ~SerialPeripheralCtrl() override;

    bool openSerial();
    bool sendCommand(const QString& cmd);

    /* 【P1-12修复】解析STM32响应/主动上报 */
    void parseResponse(const QByteArray& line);

    /* 内部: 无锁发送(调用者已持有m_mutex) */
    void sendCommandUnsafe(const QString& cmd);

    /* 内部: POSIX read 读取所有可用数据并触发行解析 */
    void drainSerialBuffer();

    void loadConfig();

    mutable QMutex m_mutex;

    /* ---- POSIX原生串口: 替代 QSerialPort, 无锁文件机制 ---- */
    int             serialFd_        = -1;   /* POSIX 文件描述符 */
    QSocketNotifier* readNotifier_   = nullptr;

    QTimer*      reconnectTimer_ = nullptr;
    QTimer*      heartbeatTimer_ = nullptr;    /* P0-1: 心跳超时检测(1s轮询) */
    QTimer*      cmdTimeoutTimer_ = nullptr;   /* P0-1: 命令超时重传(500ms) */
    bool inited_    = false;
    bool alarmOn_   = false;

    /* P0-1: STM32在线监测 */
    bool    stmOnline_         = false;
    int     heartbeatMissCount_ = 0;
    int     cmdRetryCount_      = 0;
    int     m_totalFailCount    = 0;           /* P0: 连续通信失败计数(成功通信时清零) */
    QString pendingCmd_;                       /* 待重传命令 */
    int     stm32RstPin_        = -1;          /* STM32 RST GPIO引脚号 */

    /* 【Fix CS-DIAG】NAK响应诊断缓存 */
    QString m_lastNakReason;
    int     m_nakCount       = 0;

    /* 【P1-12修复】响应解析缓冲区 */
    QByteArray m_readBuffer;
    // [CRITICAL-8 Fix] 帧边界超时重置: 记录最后收到完整帧的时间(ms)
    qint64 m_lastFrameRecvMs = 0;
    // [CRITICAL-8 Fix] 连续CS校验失败计数: ≥3次→链路重置
    int    m_consecutiveCsFails = 0;

    /* 【P0-06修复】传感器数据缓存(由 onSerialReadable 异步更新) */
    float  m_cachedLux       = 0.0f;
    int    m_cachedBright    = 0;
    int    m_cachedSlotCount = 0;
    int    m_cachedLightMode = 0;   /* 【S-01】1=AUTO/0=MANUAL/-1=OFF */
    bool   m_sensorDataValid = false;

    /* 【P0-06修复】自检响应缓存 */
    QString m_selfTestResult;
    bool    m_selfTestDone   = false;

    // 配置参数
    QString portName_       = "/dev/ttyS9";  /* 【默认设备节点】可通过 peripheral_config.ini 覆盖 */
    int     baudRate_       = 115200;
    int     dataBits_       = 8;
    int     stopBits_       = 1;
    QString parity_         = "none";
    int     reconnectIntervalMs_ = 2000;

    /* 【P2-10修复】舵机剔除角度从配置读取 */
    int     rejectAngle1_   = 45;
    int     rejectAngle2_   = 135;

    int beepChan_  = 1;
    int redChan_   = 1;
    int greenChan_ = 2;
};

#endif // SERIAL_PERIPHERAL_CTRL_H
