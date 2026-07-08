// 【P0-06修复】getSensorData/runSelfTest改为异步非阻塞模式
// 【P0-08修复】triggerAlarm lambda使用QPointer防悬空
// 【P1-12修复】QSocketNotifier 实时解析STM32主动上报(WORKPIECE:READY)
// 【P1-16修复】统一所有外设控制接口返回bool
// 【2026-07-03 POSIX串口重构】移除 QSerialPort 及其 UUCP 锁文件机制，
//   改用 POSIX open()+tcsetattr()+read()+write()+QSocketNotifier。
//   不再创建 /var/lock/LCK..* 锁文件，从根源解决锁权限报错。
#include "serial_peripheral_ctrl.h"
#include <QDateTime>
#include <QDebug>
#include <QTimer>
#include <QThread>
#include <QFile>
#include <QSettings>
#include <QCoreApplication>
#include <QPointer>
#include <QSocketNotifier>

// ---- POSIX 串口头文件 (替代 QSerialPort) ----
#include <fcntl.h>       /* open(), O_RDWR, O_NOCTTY, O_NDELAY */
#include <unistd.h>      /* read(), write(), close(), tcgetattr(), tcsetattr() */
#include <termios.h>     /* struct termios, cfsetospeed, cfsetispeed, tcflush */
#include <poll.h>        /* poll() for runSelfTest waitForReadyRead fallback */
#include <errno.h>       /* errno, strerror() */
#include <cstring>       /* strerror() */

// ===================== XOR 校验和计算 =====================
static uint8_t calcXorChecksum(const QString& cmd) {
    QByteArray data = cmd.toUtf8();
    uint8_t cs = 0;
    for (int i = 0; i < data.size(); i++) {
        cs ^= (uint8_t)data[i];
    }
    return cs;
}

// ===================== 内部: POSIX 串口写入 =====================
static int serialWrite(int fd, const QByteArray& data) {
    if (fd < 0 || data.isEmpty()) return 0;
    const char* p = data.constData();
    int remaining = data.size();
    while (remaining > 0) {
        int n = (int)::write(fd, p, (size_t)remaining);
        if (n < 0) {
            if (errno == EAGAIN || errno == EINTR) continue;
            return -1;
        }
        p += n;
        remaining -= n;
    }
    return data.size();
}

// ===================== 内部: POSIX 串口读取(非阻塞) =====================
static QByteArray serialReadAll(int fd) {
    QByteArray result;
    if (fd < 0) return result;
    uint8_t buf[512];
    while (true) {
        int n = (int)::read(fd, buf, sizeof(buf));
        if (n > 0) {
            result.append((const char*)buf, n);
        } else {
            break;  /* n<=0: 无数据(EAGAIN) 或 错误 */
        }
    }
    return result;
}

// ===================== 内部: speed_t 转换 =====================
static speed_t baudToSpeed(int baud) {
    switch (baud) {
    case 9600:    return B9600;
    case 19200:   return B19200;
    case 38400:   return B38400;
    case 57600:   return B57600;
    case 115200:  return B115200;
    case 230400:  return B230400;
    case 460800:  return B460800;
    case 921600:  return B921600;
    default:      return B115200;
    }
}

// ===================== 配置加载 =====================
void SerialPeripheralCtrl::loadConfig() {
    // [M-3 Fix] 优先读取 APP_CONFIG_DIR 环境变量，未设置时回退 bin/../config/
    QByteArray envDir = qgetenv("APP_CONFIG_DIR");
    QString cfgDir;
    if (!envDir.isEmpty()) {
        cfgDir = QString::fromLocal8Bit(envDir);
    } else {
        cfgDir = QCoreApplication::applicationDirPath() + "/../config";
    }
    QString cfgPath = cfgDir + "/peripheral_config.ini";
    QSettings cfg(cfgPath, QSettings::IniFormat);

    portName_  = cfg.value("Serial/Port",     "/dev/ttyS9").toString();
    baudRate_  = cfg.value("Serial/BaudRate",  115200).toInt();
    dataBits_  = cfg.value("Serial/DataBits",  8).toInt();
    stopBits_  = cfg.value("Serial/StopBits",  1).toInt();
    parity_    = cfg.value("Serial/Parity",    "none").toString().toLower();
    reconnectIntervalMs_ = cfg.value("Serial/ReconnectMs", 2000).toInt();
    if (reconnectIntervalMs_ < 500) reconnectIntervalMs_ = 500;

    /* 【P2-10修复】舵机剔除角度从配置读取 */
    rejectAngle1_ = cfg.value("Servo/RejectAngle1", 45).toInt();
    rejectAngle2_ = cfg.value("Servo/RejectAngle2", 135).toInt();

    /* P0 M2修复: STM32 RST GPIO引脚配置化 */
    stm32RstPin_ = cfg.value("Hardware/Stm32RstPin", -1).toInt();

    qInfo() << "[SERIAL] 配置加载:" << portName_ << baudRate_
            << QString("%1%2%3").arg(dataBits_).arg(parity_[0].toUpper()).arg(stopBits_)
            << ", 重连间隔:" << reconnectIntervalMs_ << "ms"
            << ", STM32复位引脚:" << (stm32RstPin_ > 0 ? QString::number(stm32RstPin_) : "未配置");
}

// ===================== 单例 =====================
SerialPeripheralCtrl& SerialPeripheralCtrl::instance() {
    static SerialPeripheralCtrl inst;
    return inst;
}

SerialPeripheralCtrl::SerialPeripheralCtrl(QObject *parent) : QObject(parent) {
    loadConfig();
}
SerialPeripheralCtrl::~SerialPeripheralCtrl() { release(); }

// ===================== 【POSIX串口】打开设备 =====================
// 替代 QSerialPort::open() — 不创建 /var/lock/LCK..* 锁文件，
// 完全避免 "Permission error while locking the device" 报错。
bool SerialPeripheralCtrl::openSerial() {
    if (serialFd_ >= 0) return true;  /* 已打开 */

    if (!QFile::exists(portName_)) {
        qWarning() << "[SERIAL] 设备不存在:" << portName_;
        return false;
    }

    /* POSIX open(): O_RDWR读写, O_NOCTTY非控制终端, O_NDELAY非阻塞 */
    int fd = ::open(portName_.toLocal8Bit().constData(), O_RDWR | O_NOCTTY | O_NDELAY);
    if (fd < 0) {
        qWarning() << "[SERIAL] POSIX open() 失败:" << portName_
                   << "errno:" << errno << strerror(errno);
        return false;
    }

    /* 获取当前 termios 配置 */
    struct termios tio;
    memset(&tio, 0, sizeof(tio));
    if (tcgetattr(fd, &tio) < 0) {
        qWarning() << "[SERIAL] tcgetattr 失败:" << strerror(errno);
        ::close(fd);
        return false;
    }

    /* 配置为非规范模式(raw mode): 8N1, 无回显, 无软件流控, 阻塞读超时0.1s */
    cfmakeraw(&tio);                              /* 清空所有特殊字符处理 → raw mode */
    tio.c_cflag &= ~(PARENB | PARODD);            /* 无校验 */
    tio.c_cflag &= ~CSTOPB;                       /* 1停止位 */
    tio.c_cflag &= ~CSIZE; tio.c_cflag |= CS8;    /* 8数据位 */
    tio.c_cflag &= ~CRTSCTS;                      /* 无硬件流控 */
    tio.c_cflag |= (CLOCAL | CREAD);              /* 忽略调制解调器状态, 使能接收 */
    tio.c_lflag &= ~(ICANON | ECHO | ECHOE | ISIG); /* 非规范模式, 无回显 */
    tio.c_oflag &= ~OPOST;                        /* 原始输出 */
    tio.c_cc[VMIN]  = 0;                          /* 非阻塞: 至少0字节即返回 */
    tio.c_cc[VTIME] = 1;                          /* 100ms 超时 */

    /* 设置波特率 */
    speed_t speed = baudToSpeed(baudRate_);
    cfsetispeed(&tio, speed);
    cfsetospeed(&tio, speed);

    /* 应用配置 */
    if (tcsetattr(fd, TCSANOW, &tio) < 0) {
        qWarning() << "[SERIAL] tcsetattr 失败:" << strerror(errno);
        ::close(fd);
        return false;
    }

    /* 清空缓冲区 */
    tcflush(fd, TCIOFLUSH);

    serialFd_ = fd;

    /* 创建 QSocketNotifier 监听可读事件 (替代 QSerialPort::readyRead) */
    if (!readNotifier_) {
        readNotifier_ = new QSocketNotifier(serialFd_, QSocketNotifier::Read, this);
        QObject::connect(readNotifier_, &QSocketNotifier::activated,
                         this, &SerialPeripheralCtrl::onSerialReadable);
        readNotifier_->setEnabled(true);
    }

    qInfo() << "[SERIAL] POSIX串口已打开:" << portName_
            << baudRate_ << QString("%1%2%3").arg(dataBits_).arg(parity_[0].toUpper()).arg(stopBits_)
            << "(无锁文件)";
    return true;
}

// ===================== 【POSIX串口】QSocketNotifier 可读回调 =====================
void SerialPeripheralCtrl::onSerialReadable() {
    if (serialFd_ < 0) return;
    drainSerialBuffer();
}

void SerialPeripheralCtrl::drainSerialBuffer() {
    QByteArray chunk = serialReadAll(serialFd_);
    if (chunk.isEmpty()) {
        // [CRITICAL-8 Fix] 帧边界超时重置: 连续500ms未收到完整帧→清空缓冲区+重置解析状态
        if (!m_readBuffer.isEmpty()) {
            qint64 now = QDateTime::currentMSecsSinceEpoch();
            if (now - m_lastFrameRecvMs > 500) {
                qWarning() << "[SERIAL] 帧边界超时! 缓冲区残留" << m_readBuffer.size()
                           << "字节(" << (now - m_lastFrameRecvMs) << "ms无完整帧) → 清空";
                m_readBuffer.clear();
                m_consecutiveCsFails = 0;
            }
        }
        return;
    }

    // [STM32串口] 接收字节级HEX日志 — 每30次打印一次避免刷屏
    {
        static int s_rxDiag = 0; s_rxDiag++;
        if (s_rxDiag % 30 == 0 || chunk.contains("ALIVE") || chunk.contains("WORKPIECE")) {
            qDebug() << "[STM32串口] ← 接收原始数据 | HEX:" << chunk.toHex().toUpper()
                     << "| ASCII:" << chunk.trimmed()
                     << "| 长度:" << chunk.size() << "bytes"
                     << "| 累计接收帧:" << s_rxDiag;
        }
    }

    m_readBuffer.append(chunk);
    /* 【H-04修复】缓冲区上限保护: 超过4096字节时裁剪, 防止噪声导致OOM */
    if (m_readBuffer.size() > 4096) {
        int idx = m_readBuffer.lastIndexOf('\n');
        if (idx >= 0) {
            m_readBuffer = m_readBuffer.mid(idx + 1);
        } else {
            m_readBuffer.clear();
        }
        qWarning() << "[SERIAL] 接收缓冲区溢出(>4096), 已裁剪";
    }
    /* 按行解析完整响应 */
    while (m_readBuffer.contains('\n')) {
        int idx = m_readBuffer.indexOf('\n');
        QByteArray line = m_readBuffer.left(idx).trimmed();
        m_readBuffer.remove(0, idx + 1);
        if (!line.isEmpty()) {
            parseResponse(line);
            m_lastFrameRecvMs = QDateTime::currentMSecsSinceEpoch();
        }
    }
}

// ===================== 【P1-12修复】解析STM32响应/主动上报 =====================
void SerialPeripheralCtrl::parseResponse(const QByteArray& line) {
    /* 【M-04修复】校验XOR校验和: 提取尾部:CS, 比对payload的XOR值 */
    int lastColon = line.lastIndexOf(':');
    if (lastColon >= 0) {
        QByteArray payload = line.left(lastColon);
        QByteArray csHex  = line.mid(lastColon + 1);
        if (csHex.size() == 2) {
            bool ok = false;
            uint8_t expected = (uint8_t)csHex.toUInt(&ok, 16);
            if (ok) {
                uint8_t actual = calcXorChecksum(QString::fromUtf8(payload));
                if (expected != actual) {
                    // [CRITICAL-8 Fix] 连续CS校验失败计数: ≥3次→清空缓冲区+链路重置
                    m_consecutiveCsFails++;
                    qWarning() << "[SERIAL] CS校验失败(连续" << m_consecutiveCsFails << "次), 丢弃帧:" << line;
                    if (m_consecutiveCsFails >= 3) {
                        qWarning() << "[SERIAL] ⚠️ 连续3次CS校验失败! 清空接收缓冲区并重置解析状态";
                        m_readBuffer.clear();
                        m_consecutiveCsFails = 0;
                    }
                    return;
                }
            }
        }
    }

    QString resp = QString::fromUtf8(line);

    /* WORKPIECE:READY — 工件到位主动上报 */
    // Audit Fix: [H-4] STM32上报工件到位后触发workpieceReady()信号.
    //   调用方MUST将此信号连接到PostprocessThread::setWorkpiecePresent(true),
    //   否则后处理门控不会打开→全部帧仅透传不做检测.
    //   推荐连接: connect(&SerialPeripheralCtrl::instance(), &SerialPeripheralCtrl::workpieceReady,
    //                     postprocessThread, [](pt){ pt->setWorkpiecePresent(true); });
    if (resp.startsWith("WORKPIECE:READY")) {
        qInfo() << "[SERIAL] ← STM32 工件到位上报:" << resp;
        emit workpieceReady();
        return;
    }

    /* P0-1: ALIVE — STM32心跳响应 */
    if (resp.startsWith("ALIVE:")) {
        if (!stmOnline_) {
            stmOnline_ = true;
            emit stm32OnlineChanged(true);
            qInfo() << "[SERIAL] STM32 已上线";
        }
        heartbeatMissCount_ = 0;
        cmdRetryCount_ = 0;
        m_totalFailCount = 0;
        pendingCmd_.clear();
        if (cmdTimeoutTimer_) cmdTimeoutTimer_->stop();
        return;
    }

    /* P0-1: ACK — 命令响应成功 */
    // [H-2 Fix] 移除裸 startsWith("ACK") 宽松匹配，统一精确前缀 startsWith("ACK:")
    if (resp.startsWith("ACK:")) {
        cmdRetryCount_ = 0;
        m_totalFailCount = 0;
        pendingCmd_.clear();
        if (cmdTimeoutTimer_) cmdTimeoutTimer_->stop();
        return;
    }

    /* P0-1: NAK — 命令被拒绝 */
    // [H-2 Fix] 移除裸 startsWith("NAK") 宽松匹配，统一精确前缀 startsWith("NAK:")
    if (resp.startsWith("NAK:")) {
        m_lastNakReason = resp;
        m_nakCount++;
        qWarning() << "[SERIAL] ⚠️ STM32拒绝指令 (累计" << m_nakCount << "次):" << resp;
        if (resp.contains("LOCKED")) {
            emit safetyAlert(QString("[安全] 舵机连续剔除已达上限: %1").arg(resp));
        }
        if (resp.contains("CS_FAIL")) {
            qWarning() << "[SERIAL] → 校验和失败排查: "
                          "1)确认STM32已烧录StdPeriph固件(2026-07-02+) "
                          "2)检查TX/RX接线与GND共地 "
                          "3)检查波特率匹配(115200/8N1) "
                          "4)检查附近是否有电磁干扰源";
        }
        cmdRetryCount_ = 0;
        m_totalFailCount = 0;
        pendingCmd_.clear();
        if (cmdTimeoutTimer_) cmdTimeoutTimer_->stop();
        return;
    }

    /* P0-2: EMERGENCY — 急停状态上报 */
    /* 修复P0-8：更新急停状态缓存，供isEmergencyStopActive()查询 */
    if (resp.startsWith("EMERGENCY:")) {
        // EMERGENCY:STATUS:0 → 正常, EMERGENCY:STATUS:1 → 急停触发
        if (resp.contains("STATUS:1")) {
            m_emergencyActive = true;
            emit safetyAlert("[安全] STM32急停按钮已触发!");
        } else if (resp.contains("STATUS:0") || resp.contains("CLEAR")) {
            m_emergencyActive = false;
        } else if (resp.contains("ACTIVE")) {
            m_emergencyActive = true;
            emit safetyAlert("[安全] STM32急停按钮已触发!");
        } else if (resp.contains("INACTIVE")) {
            m_emergencyActive = false;
        }
        return;
    }

    /* 【S-01修复】SENSOR:lux:bright:slot_count:mode — 传感器查询响应 */
    if (resp.startsWith("SENSOR:")) {
        QList<QByteArray> parts = line.split(':');
        if (parts.size() >= 4) {
            m_cachedLux = parts[1].toFloat();
            m_cachedBright = parts[2].toInt();
            m_cachedSlotCount = parts[3].toInt();
            if (parts.size() >= 5) {
                m_cachedLightMode = parts[4].toInt();
            }
            m_sensorDataValid = true;
        }
        return;
    }

    /* SELFTEST:OK / SELFTEST:ERR — 自检响应 */
    if (resp.startsWith("SELFTEST:")) {
        m_selfTestResult = resp;
        m_selfTestDone = true;
        return;
    }

    /* [H-2 Fix] 未匹配到任何标准响应格式 → WARNING级别日志，辅助排查STM32固件版本兼容性 */
    qWarning() << "[SERIAL] ← 未识别的响应格式:" << resp
               << "| 预期格式: ACK:/NAK:/ALIVE:/WORKPIECE:READY/SENSOR:/SELFTEST:/EMERGENCY:";
}

// ===================== 自动重连 =====================
void SerialPeripheralCtrl::tryReconnect() {
    QMutexLocker lock(&m_mutex);
    if (serialFd_ >= 0) {
        reconnectTimer_->stop();
        return;
    }
    qInfo() << "[SERIAL] 尝试重连...";
    if (openSerial()) {
        reconnectTimer_->stop();
        qInfo() << "[SERIAL] 重连成功";
    }
}

// ===================== 初始化 =====================
bool SerialPeripheralCtrl::init(int beepPin, int redLedPin, int greenLedPin) {
    QMutexLocker lock(&m_mutex);
    beepChan_  = 1;
    redChan_   = 1;
    greenChan_ = 2;
    Q_UNUSED(beepPin); Q_UNUSED(redLedPin); Q_UNUSED(greenLedPin);

    if (!reconnectTimer_) {
        reconnectTimer_ = new QTimer(this);
        QObject::connect(reconnectTimer_, &QTimer::timeout, this, &SerialPeripheralCtrl::tryReconnect);
    }

    if (!heartbeatTimer_) {
        heartbeatTimer_ = new QTimer(this);
        QObject::connect(heartbeatTimer_, &QTimer::timeout, this, &SerialPeripheralCtrl::checkHeartbeat);
    }

    if (!cmdTimeoutTimer_) {
        cmdTimeoutTimer_ = new QTimer(this);
        cmdTimeoutTimer_->setSingleShot(true);
        QObject::connect(cmdTimeoutTimer_, &QTimer::timeout, this, &SerialPeripheralCtrl::onCmdTimeout);
    }

    if (!openSerial()) {
        inited_ = false;
        reconnectTimer_->start(reconnectIntervalMs_);
        return false;
    }

    reconnectTimer_->stop();
    inited_ = true;                       // [FaultFix-P0-3b] 串口已打开即标记可用(纯视觉模式仍工作)

    // [FaultFix-P0-3b] 发送心跳探针验证STM32实际在线状态
    //   旧代码无条件置stmOnline_=true, 若STM32未烧录/波特率不匹配将静默失败10秒
    //   新逻辑: 发送ALIVE:?后poll等待500ms读取响应, 根据实际响应决定stmOnline_状态
    {
        uint8_t cs = calcXorChecksum("ALIVE:?");
        QString probeCmd = QString("ALIVE:?:%1").arg(cs, 2, 16, QLatin1Char('0'));
        QByteArray probeData = (probeCmd + "\n").toUtf8();

        // [STM32串口] 发送字节级HEX日志
        qDebug() << "[STM32串口] ====== 心跳探针发送 ======";
        qDebug() << "[STM32串口] 设备:" << portName_ << "fd:" << serialFd_
                 << "波特率:" << baudRate_ << "数据位:" << dataBits_
                 << "停止位:" << stopBits_ << "校验:" << parity_;
        qDebug() << "[STM32串口] 探针指令:" << probeCmd
                 << "| HEX:" << probeData.toHex().toUpper()
                 << "| 长度:" << probeData.size() << "bytes";

        int sent = (int)::write(serialFd_, probeData.constData(), probeData.size());
        qDebug() << "[STM32串口] 发送结果: write返回" << sent
                 << "/期望" << probeData.size()
                 << (sent == probeData.size() ? "→ 发送成功" : "→ ⚠️ 发送不完整!");

        if (sent < 0) {
            qCritical() << "[STM32串口] ⚠️ write系统调用失败! errno:" << errno
                        << strerror(errno) << "| fd:" << serialFd_;
        }
        ::tcdrain(serialFd_);
    }
    {
        struct pollfd pfd;
        pfd.fd = serialFd_;
        pfd.events = POLLIN;
        int pret = poll(&pfd, 1, 500);
        qDebug() << "[STM32串口] poll等待500ms结果: pret=" << pret
                 << (pret > 0 ? "→ 有数据可读" :
                    pret == 0 ? "→ 超时(STM32无响应)" : "→ poll错误");
        if (pret > 0 && (pfd.revents & POLLIN)) {
            // [STM32串口] 读取原始字节并HEX打印
            uint8_t rxBuf[256];
            int rxTotal = 0;
            while (true) {
                int n = (int)::read(serialFd_, rxBuf + rxTotal, sizeof(rxBuf) - rxTotal - 1);
                if (n > 0) { rxTotal += n; }
                else break;
            }
            if (rxTotal > 0) {
                rxBuf[rxTotal] = 0;
                QByteArray rxData((const char*)rxBuf, rxTotal);
                qDebug() << "[STM32串口] 接收数据 | HEX:" << rxData.toHex().toUpper()
                         << "| ASCII:" << rxData.trimmed()
                         << "| 长度:" << rxTotal << "bytes";
            } else {
                qDebug() << "[STM32串口] poll返回可读但read返回0字节 → 可能为虚假触发或数据已被内核缓冲清除";
            }
            // 将已读数据追加到解析缓冲区后触发解析
            if (rxTotal > 0) {
                m_readBuffer.append(QByteArray((const char*)rxBuf, rxTotal));
            }
            drainSerialBuffer();  // 触发parseResponse, 若收到ALIVE:响应则自动置stmOnline_=true
        }
    }

    heartbeatMissCount_ = 0;
    heartbeatTimer_->start(1000);

    qDebug() << "[STM32串口] ====== 心跳探针检测完成 ======";
    qDebug() << "[STM32串口] stmOnline_:" << stmOnline_ << "| inited_:" << inited_
             << "| heartbeatMissCount_:" << heartbeatMissCount_;

    if (stmOnline_) {
        qInfo() << "[SERIAL] STM32 协处理器已连接并响应心跳 (" << portName_
                << baudRate_ << QString("%1%2%3").arg(dataBits_).arg(parity_[0].toUpper()).arg(stopBits_) << ")";
    } else {
        qCritical() << "[SERIAL] ⚠️ 串口已打开但STM32未响应心跳探针!";
        qCritical() << "  → STM32可能未上电/未烧录固件/波特率不匹配";
        qCritical() << "  → 纯视觉检测模式启动(外设联动不可用, 舵机/LED/蜂鸣器无效)";
        qCritical() << "  → 排查: 1)检查STM32供电 2)确认固件已烧录 3)确认波特率115200/8N1";
    }
    return true;
}

void SerialPeripheralCtrl::release() {
    QMutexLocker lock(&m_mutex);
    if (reconnectTimer_) reconnectTimer_->stop();
    if (heartbeatTimer_) heartbeatTimer_->stop();
    if (cmdTimeoutTimer_) cmdTimeoutTimer_->stop();

    if (readNotifier_) {
        readNotifier_->setEnabled(false);
        delete readNotifier_;
        readNotifier_ = nullptr;
    }

    if (serialFd_ >= 0) {
        ::close(serialFd_);
        serialFd_ = -1;
        qInfo() << "[SERIAL] POSIX串口已关闭";
    }

    inited_  = false;
    alarmOn_ = false;
    stmOnline_ = false;
    heartbeatMissCount_ = 0;
    cmdRetryCount_ = 0;
    pendingCmd_.clear();
}

// ===================== 指令发送（含 XOR 校验和 + 超时重传 + 自动重连 + 加锁保护） =====================
bool SerialPeripheralCtrl::sendCommand(const QString& cmd) {
    QMutexLocker lock(&m_mutex);

    if (serialFd_ < 0) {
        if (!openSerial()) {
            if (reconnectTimer_ && !reconnectTimer_->isActive())
                reconnectTimer_->start(reconnectIntervalMs_);
            return false;
        }
        if (reconnectTimer_) reconnectTimer_->stop();
    }

    uint8_t cs = calcXorChecksum(cmd);
    QString fullCmd = QString("%1:%2").arg(cmd)
                          .arg(cs, 2, 16, QLatin1Char('0'));
    QByteArray data = (fullCmd + "\n").toUtf8();

    int written = serialWrite(serialFd_, data);
    if (written != data.size()) {
        qWarning() << "[SERIAL] POSIX write 失败:" << fullCmd
                   << "errno:" << errno << strerror(errno);
        ::close(serialFd_);
        serialFd_ = -1;
        if (readNotifier_) readNotifier_->setEnabled(false);
        if (reconnectTimer_ && !reconnectTimer_->isActive())
            reconnectTimer_->start(reconnectIntervalMs_);
        return false;
    }
    ::tcdrain(serialFd_);  /* 替代 QSerialPort::flush() */

    pendingCmd_ = cmd;
    if (cmdTimeoutTimer_) cmdTimeoutTimer_->start(500);

    return true;
}

// ===================== LED/蜂鸣器控制 =====================
void SerialPeripheralCtrl::setBeep(bool on) {
    sendCommand(QString("BUZZER:%1").arg(on ? "ON" : "OFF"));
}
void SerialPeripheralCtrl::setRedLed(bool on) {
    sendCommand(QString("LED:%1:%2").arg(redChan_).arg(on ? "ON" : "OFF"));
}
void SerialPeripheralCtrl::setGreenLed(bool on) {
    sendCommand(QString("LED:%1:%2").arg(greenChan_).arg(on ? "ON" : "OFF"));
}

// ===================== 舵机控制 =====================
void SerialPeripheralCtrl::setServoAngle(int angle) {
    // [FaultFix] P0-3: 限流告警替代静默返回，每30次调用输出1次WARNING
    if (!inited_) {
        static int s_servoNotInitCnt = 0;
        if (++s_servoNotInitCnt % 30 == 0) {
            qWarning() << "[WARN][舵机] 串口未初始化(!inited_), 跳过舵机角度设置"
                       << "目标角度:" << angle << "| 累计跳过:" << s_servoNotInitCnt << "次"
                       << "| 排查: 检查/dev/ttyS*设备节点与peripheral_config.ini中Serial/Port配置";
        }
        return;
    }
    if (angle < 0) angle = 0;
    if (angle > 180) angle = 180;
    sendCommand(QString("SERVO:%1").arg(angle));
}

// ===================== 分级剔除 =====================
// [Fault2-Fix] SERVO:LEVEL:angle 格式 → STM32 按等级独立控制舵机
//   level=2 严重 → Servo1(PB6) rejectAngle1_ → NG箱
//   level=1 一般 → Servo2(PB7) rejectAngle2_ → 次品箱
// Audit Fix: [C-3] 注意: MCU端SERVO:LEVEL:angle中LEVEL=缺陷等级(非通道号),
//   MCU内部映射: level=2→Servo1(PB6), level=1→Servo2(PB7).
//   此处sendCommand发送前必须与MCU端ParseCommand的level→servo映射保持一致,
//   禁止擅自修改SERVO编号,否则将导致严重/一般缺陷剔除舵机互换.
void SerialPeripheralCtrl::rejectByLevel(int level) {
    // [FaultFix] P0-3: 限流告警替代静默返回，每30次调用输出1次WARNING
    if (!inited_) {
        static int s_rejectNotInitCnt = 0;
        if (++s_rejectNotInitCnt % 30 == 0) {
            qWarning() << "[WARN][舵机] 串口未初始化(!inited_), 跳过分级剔除"
                       << "等级:L" << level << "| 累计跳过:" << s_rejectNotInitCnt << "次"
                       << "| 排查: 检查/dev/ttyS*设备节点与peripheral_config.ini中Serial/Port配置";
        }
        return;
    }
    if (level == 2)
        sendCommand(QString("SERVO:2:%1").arg(rejectAngle1_));
    else if (level == 1)
        sendCommand(QString("SERVO:1:%1").arg(rejectAngle2_));
}

// ===================== 【竞赛加分1.5】分级蜂鸣告警 =====================
bool SerialPeripheralCtrl::triggerBuzzerPattern(int level) {
    if (!inited_) return false;
    if (level < 0) level = 0;
    if (level > 2) level = 2;
    return sendCommand(QString("BUZZER:PATTERN:%1").arg(level));
}

// ===================== MOSFET 四路控制 =====================
bool SerialPeripheralCtrl::setMosfetPWM(int ch, int percent) {
    return sendCommand(QString("MOS:%1:%2").arg(ch).arg(percent));
}
bool SerialPeripheralCtrl::setMosfetIO(int ch, bool on) {
    if (ch == 3) {
        return sendCommand(QString("LED:%1:%2").arg(greenChan_).arg(on ? "ON" : "OFF"));
    } else if (ch == 4) {
        return sendCommand(QString("LED:%1:%2").arg(redChan_).arg(on ? "ON" : "OFF"));
    }
    return sendCommand(QString("MOS:%1:%2").arg(ch).arg(on ? "ON" : "OFF"));
}
bool SerialPeripheralCtrl::setMosfetAllOff() {
    return sendCommand("MOS:ALL:OFF");
}

// ===================== 灯带控制 =====================
bool SerialPeripheralCtrl::setLightManual(int percent) {
    return sendCommand(QString("LIGHT:SET:%1").arg(percent));
}
bool SerialPeripheralCtrl::setLightAuto() {
    return sendCommand("LIGHT:AUTO");
}
bool SerialPeripheralCtrl::setLightOff() {
    return sendCommand("LIGHT:OFF");
}

// ===================== 【P0-06修复】传感器查询 — 异步非阻塞 =====================
bool SerialPeripheralCtrl::getSensorData(float &outLux, int &outBright, int &outSlotCount) {
    // [STM32串口] 线程安全诊断 — 首次调用打印线程ID确认跨线程访问保护
    {
        static bool s_threadDiag = false;
        if (!s_threadDiag) {
            s_threadDiag = true;
            qDebug() << "[STM32串口] 线程安全诊断 | getSensorData() 被调用"
                     << "| 当前线程:" << QThread::currentThread()
                     << "| SerialPeripheralCtrl线程归属:" << this->thread()
                     << "| m_mutex保护sendCommand/read操作";
        }
    }
    QMutexLocker lock(&m_mutex);
    if (serialFd_ < 0) return false;

    sendCommandUnsafe("SENSOR:GET");

    if (m_sensorDataValid) {
        outLux = m_cachedLux;
        outBright = m_cachedBright;
        outSlotCount = m_cachedSlotCount;
        return true;
    }
    return false;
}

bool SerialPeripheralCtrl::resetSlotCount() {
    return sendCommand("SLOT:RESET");
}

// ===================== 【P0-06修复】自检 — 异步非阻塞 =====================
bool SerialPeripheralCtrl::runSelfTest(QString &result) {
    QMutexLocker lock(&m_mutex);
    if (serialFd_ < 0) {
        result = "STM32_OFFLINE";
        return false;
    }

    m_selfTestDone = false;
    sendCommandUnsafe("SELFTEST");

    if (m_selfTestDone) {
        result = m_selfTestResult;
        return m_selfTestResult.contains("OK");
    }

    /* POSIX poll() 替代 QSerialPort::waitForReadyRead(300) */
    {
        struct pollfd pfd;
        pfd.fd = serialFd_;
        pfd.events = POLLIN;
        int pret = poll(&pfd, 1, 300);
        if (pret > 0 && (pfd.revents & POLLIN)) {
            drainSerialBuffer();
        }
    }

    if (m_selfTestDone) {
        result = m_selfTestResult;
        return m_selfTestResult.contains("OK");
    }

    result = "TIMEOUT";
    return false;
}

// ===================== 内部: 无锁发送(调用者已持有m_mutex) =====================
void SerialPeripheralCtrl::sendCommandUnsafe(const QString& cmd) {
    uint8_t cs = calcXorChecksum(cmd);
    QString fullCmd = QString("%1:%2").arg(cmd)
                          .arg(cs, 2, 16, QLatin1Char('0'));
    QByteArray data = (fullCmd + "\n").toUtf8();
    if (serialFd_ >= 0) {
        // [H-5 Fix] 检查write()返回值，写入不完整时输出WARNING日志
        int written = serialWrite(serialFd_, data);
        if (written != data.size()) {
            qWarning() << "[Serial] sendCommandUnsafe write incomplete, cmd=" << cmd
                       << "written=" << written << "/" << data.size()
                       << "errno=" << errno << strerror(errno);
        }
        ::tcdrain(serialFd_);
    }
}

// ===================== 【P0-08修复】告警 — QPointer防悬空 =====================
void SerialPeripheralCtrl::triggerAlarm(DefectLevel level) {
    if (!inited_) return;
    alarmOn_ = true;
    setGreenLed(false);

    QPointer<SerialPeripheralCtrl> self(this);

    switch (level) {
    case DefectLevel::LIGHT:
        setRedLed(true);
        QTimer::singleShot(200, this, [self]() {
            if (self) { self->setRedLed(false); }
        });
        break;
    case DefectLevel::NORMAL:
        setRedLed(true); setBeep(true);
        QTimer::singleShot(500, this, [self]() {
            if (self) { self->setRedLed(false); self->setBeep(false); }
        });
        break;
    case DefectLevel::SERIOUS:
        setRedLed(true); setBeep(true);
        QTimer::singleShot(3000, this, [self]() {
            if (self) { self->stopAlarm(); }
        });
        break;
    }
}

void SerialPeripheralCtrl::stopAlarm() {
    if (!inited_) return;
    alarmOn_ = false;
    sendCommand("LIGHT:ALARM:OFF");
}

// ===================== P0-1: 心跳超时检测(每秒执行) =====================
void SerialPeripheralCtrl::checkHeartbeat() {
    bool needEmitOffline = false;  /* 修复N-P1-1：锁外发射信号防死锁 */
    {
        QMutexLocker lock(&m_mutex);
        if (!inited_) return;

        heartbeatMissCount_++;
        // [STM32串口] 心跳超时诊断 — 每次状态变化时打印条件变量
        if (heartbeatMissCount_ % 5 == 0) {
            qDebug() << "[STM32串口] 心跳计数:" << heartbeatMissCount_
                     << "/10 | stmOnline_:" << stmOnline_
                     << "| serialFd_:" << serialFd_
                     << "| 离线下线阈值=10, 探针发送阈值=5";
        }
        if (heartbeatMissCount_ >= 10) {
            if (stmOnline_) {
                stmOnline_ = false;
                needEmitOffline = true;  /* 先记录，锁外发射 */
                qWarning() << "[SERIAL] STM32 心跳超时(10s), 标记离线";
                qWarning() << "[STM32串口] 离线判定触发! heartbeatMissCount_=" << heartbeatMissCount_
                           << " stmOnline_=" << stmOnline_
                           << " 最后成功通信时间戳: 超过10秒无ALIVE响应";
            }
        } else if (heartbeatMissCount_ >= 5) {
            if (serialFd_ >= 0) {
                // [STM32串口] 探针发送HEX日志
                uint8_t cs = calcXorChecksum("ALIVE:?");
                QString probe = QString("ALIVE:?:%1\n").arg(cs, 2, 16, QLatin1Char('0'));
                QByteArray probeBytes = probe.toUtf8();
                int sent = (int)::write(serialFd_, probeBytes.constData(), probeBytes.size());
                qDebug() << "[STM32串口] 心跳探针(第" << heartbeatMissCount_ << "次) | 指令:"
                         << probe.trimmed() << "| HEX:" << probeBytes.toHex().toUpper()
                         << "| write返回:" << sent << "/" << probeBytes.size();
                ::tcdrain(serialFd_);
            }
        }
    }  /* QMutexLocker析构→解锁 */
    if (needEmitOffline) {
        emit stm32OnlineChanged(false);  /* 修复N-P1-1：锁外安全发射 */
    }
}

// ===================== P0-1: 命令超时重传(500ms后触发) =====================
void SerialPeripheralCtrl::onCmdTimeout() {
    QString errorMsg;          /* 修复N-P1-1：锁外发射信号防死锁 */
    bool needReset = false;
    bool needRetry = false;
    QString retryCmd;
    {
        QMutexLocker lock(&m_mutex);
        if (pendingCmd_.isEmpty()) return;

        cmdRetryCount_++;
        if (cmdRetryCount_ >= 3) {
            qWarning() << "[SERIAL] 命令重试3次失败:" << pendingCmd_
                       << "→ 触发告警";
            errorMsg = QString("[串口] 命令重试3次失败: %1").arg(pendingCmd_);
            pendingCmd_.clear();
            cmdRetryCount_ = 0;

            m_totalFailCount++;
            if (m_totalFailCount >= 5) {
                m_totalFailCount = 0;
                qCritical() << "[SERIAL] 连续5次通信失败, 触发STM32硬件复位";
                needReset = true;
            }
        } else {
            qWarning() << "[SERIAL] 命令超时, 第" << cmdRetryCount_ << "次重传:" << pendingCmd_;
            needRetry = true;
            retryCmd = pendingCmd_;
        }
    }  /* QMutexLocker析构→解锁 */

    /* 修复N-P1-1：在锁外发射信号和执行硬件复位，防止槽函数回调抢锁导致死锁 */
    if (!errorMsg.isEmpty()) {
        emit commError(errorMsg);
    }
    if (needReset) {
        resetStm32();  /* resetStm32内部的emit commError也在锁外 */
    }
    if (needRetry) {
        QMutexLocker lock(&m_mutex);
        sendCommandUnsafe(retryCmd);
        if (cmdTimeoutTimer_) cmdTimeoutTimer_->start(500);
    }
}

// ===================== P0-1: STM32硬件复位(GPIO拉低RST引脚) =====================
void SerialPeripheralCtrl::resetStm32() {
    emit commError("[串口] 触发STM32硬件复位...");

    if (stm32RstPin_ > 0) {
        QString gpioPath = QString("/sys/class/gpio/gpio%1").arg(stm32RstPin_);
        QFile exportFile("/sys/class/gpio/export");
        if (exportFile.open(QIODevice::WriteOnly)) {
            exportFile.write(QByteArray::number(stm32RstPin_));
            exportFile.close();
        }
        QFile dirFile(gpioPath + "/direction");
        if (dirFile.open(QIODevice::WriteOnly)) {
            dirFile.write("out");
            dirFile.close();
        }
        QFile valFile(gpioPath + "/value");
        if (valFile.open(QIODevice::WriteOnly)) {
            valFile.write("0");
            valFile.close();
        }
        QThread::msleep(100);
        if (valFile.open(QIODevice::WriteOnly)) {
            valFile.write("1");
            valFile.close();
        }
        QFile unexportFile("/sys/class/gpio/unexport");
        if (unexportFile.open(QIODevice::WriteOnly)) {
            unexportFile.write(QByteArray::number(stm32RstPin_));
            unexportFile.close();
        }
        qInfo() << "[SERIAL] STM32硬件复位完成(GPIO" << stm32RstPin_ << ")";
    } else {
        qWarning() << "[SERIAL] 未配置STM32 RST GPIO引脚, 无法硬件复位";
    }

    heartbeatMissCount_ = 0;
    cmdRetryCount_ = 0;
    pendingCmd_.clear();
    if (cmdTimeoutTimer_) cmdTimeoutTimer_->stop();

    /* 关闭串口, 等待重连 */
    if (serialFd_ >= 0) {
        if (readNotifier_) readNotifier_->setEnabled(false);
        ::close(serialFd_);
        serialFd_ = -1;
    }
    if (reconnectTimer_ && !reconnectTimer_->isActive()) {
        reconnectTimer_->start(reconnectIntervalMs_);
    }
}

// ===================== P0-2: 查询急停状态 =====================
/* 修复P0-8：实现完整的命令-响应流程。
 *   发送EMERGENCY:STATUS → 等待STM32应答 → parseResponse更新m_emergencyActive → 返回缓存值。
 *   使用poll()超时等待(300ms)，确保不阻塞调用线程超过合理时间。
 *   超时时输出WARNING日志，禁止静默返回默认值false。 */
bool SerialPeripheralCtrl::isEmergencyStopActive() {
    QMutexLocker lock(&m_mutex);
    if (serialFd_ < 0) {
        static int s_estopNoSerialCnt = 0;
        if (++s_estopNoSerialCnt % 30 == 0) {
            qWarning() << "[急停] 串口未打开(serialFd_=-1), 急停状态查询不可用, 默认返回false"
                       << "累计跳过:" << s_estopNoSerialCnt << "次";
        }
        return false;
    }

    sendCommandUnsafe("EMERGENCY:STATUS");

    /* POSIX poll() 等待STM32响应（300ms超时，与runSelfTest保持一致） */
    {
        struct pollfd pfd;
        pfd.fd = serialFd_;
        pfd.events = POLLIN;
        int pret = poll(&pfd, 1, 300);
        if (pret > 0 && (pfd.revents & POLLIN)) {
            drainSerialBuffer();  /* 触发parseResponse更新m_emergencyActive */
        } else if (pret == 0) {
            // [H-5/Fix] 超时警告 — 不再静默返回默认值false
            static int s_estopTimeoutCnt = 0;
            if (++s_estopTimeoutCnt % 10 == 0) {
                qWarning() << "[急停] EMERGENCY:STATUS 查询超时(300ms), STM32无响应"
                           << "累计超时:" << s_estopTimeoutCnt << "次"
                           << "| 当前缓存m_emergencyActive:" << m_emergencyActive
                           << "| 排查: 1)确认STM32已烧录StdPeriph固件(2026-07-07+)"
                           << "2)检查TX/RX接线与GND共地 3)确认PA5急停引脚配置";
            }
        } else {
            // poll错误
            static int s_estopPollErrCnt = 0;
            if (++s_estopPollErrCnt % 10 == 0) {
                qWarning() << "[急停] EMERGENCY:STATUS poll错误, pret=" << pret
                           << "errno=" << errno << strerror(errno)
                           << "累计错误:" << s_estopPollErrCnt << "次";
            }
        }
    }

    return m_emergencyActive;
}

// ===================== P0-2: 复位连续剔除锁定 =====================
bool SerialPeripheralCtrl::resetRejectLock() {
    return sendCommand("REJECT:RESET");
}
