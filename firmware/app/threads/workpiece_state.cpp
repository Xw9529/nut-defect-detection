/* workpiece_state.cpp — 工件流水线状态机 v3.0
 *   P0-3 (2026-07-03): 全链路计时 + 异常分支处理 + 通信故障降级
 *   - 完整流程闭环: TCRT5000→上报→拍照→推理→缺陷判定→剔除→计数
 *   - 节拍计时: 工件到位→剔除完成 全链路耗时日志
 *   - 异常: 超时/通信故障/急停 均有明确状态流转, 不阻塞主线程
 */
#include "workpiece_state.h"
#include "utils/serial_peripheral_ctrl.h"
#include <QDebug>
#include <QDateTime>

WorkpieceStateMachine::WorkpieceStateMachine(QObject *parent) : QObject(parent) {
    m_pollTimer = new QTimer(this);
    m_pollTimer->setInterval(100);
    connect(m_pollTimer, &QTimer::timeout, this, &WorkpieceStateMachine::onPollTimer);

    auto& sp = SerialPeripheralCtrl::instance();

    /* 工件到位触发 */
    connect(&sp, &SerialPeripheralCtrl::workpieceReady,
            this, [this]() {
        if (m_state == WpState::EMERGENCY) {
            emit logMessage("[工件] 急停状态, 忽略工件到位事件");
            return;
        }
        if (m_state == WpState::IDLE && m_running) {
            if (isDuplicateTrigger()) {
                emit duplicateDetected("工件间隔<500ms, 忽略重复触发");
                return;
            }
            qInfo() << "[工件] STM32上报: 工件到位";
            m_lastDetectionMs = QDateTime::currentMSecsSinceEpoch();
            /* P0-3: 启动全链路计时 */
            m_pipelineTimer.start();
            setState(WpState::WORKPIECE_DETECTED);
            doCapture();
        }
    });

    /* P0-3: STM32离线 → 降级为全帧定时推理 */
    connect(&sp, &SerialPeripheralCtrl::stm32OnlineChanged,
            this, [this](bool online) {
        if (!online && m_running) {
            setState(WpState::COMM_FAULT);
            emit faultAlert("[通信] STM32离线, 降级为全帧推理模式(无外设联动)");
            emit logMessage("[通信] STM32离线, 进入降级模式");
        } else if (online && m_state == WpState::COMM_FAULT) {
            setState(WpState::IDLE);
            emit logMessage("[通信] STM32恢复在线, 恢复正常模式");
        }
    });

    /* P0-3: 安全告警(急停/舵机锁定) */
    connect(&sp, &SerialPeripheralCtrl::safetyAlert,
            this, [this](const QString& msg) {
        if (msg.contains("急停")) {
            setState(WpState::EMERGENCY);
        }
        emit faultAlert(msg);
        emit logMessage(msg);
    });

    /* P0-3: 通信异常 */
    connect(&sp, &SerialPeripheralCtrl::commError,
            this, [this](const QString& msg) {
        emit logMessage(msg);
    });
}

void WorkpieceStateMachine::start() {
    m_running = true;
    m_state = WpState::IDLE;
    m_lastDetectionMs = 0;
    m_visualCount = 0;
    m_pollTimer->start();
    SerialPeripheralCtrl::instance().setLightAuto();
    emit logMessage("[工件] 状态机启动, 等待工件到位...");
}

void WorkpieceStateMachine::stop() {
    m_running = false;
    m_pollTimer->stop();
    emit logMessage("[工件] 状态机已停止");
}

void WorkpieceStateMachine::setState(WpState s) {
    bool changed = false;
    WpState old;
    {
        QMutexLocker lock(&m_stateMutex);  /* 修复P0-5：保护m_state读写 */
        old = m_state;
        if (m_state != s) {
            m_state = s;
            changed = true;
        }
    }
    /* 修复P0-5：在锁外发射信号，防止槽函数回调导致死锁 */
    if (changed) {
        emit stateChanged(s);
        qDebug() << "[工件] 状态:" << (int)old << "→" << (int)s;
    }
}

bool WorkpieceStateMachine::isDuplicateTrigger() {
    qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (m_lastDetectionMs > 0
        && (now - m_lastDetectionMs) < m_minDetectionIntervalMs) {
        return true;
    }
    return false;
}

void WorkpieceStateMachine::onPollTimer() {
    if (!m_running) return;

    /* 代码质量修复：锁内拷贝m_state到局部变量→锁外switch，避免与setState()递归死锁。
     *   switch分支内会调用setState()，若持锁则setState()内的QMutexLocker→死锁。 */
    WpState currentState;
    {
        QMutexLocker lock(&m_stateMutex);
        currentState = m_state;
    }
    switch (currentState) {
    case WpState::CAPTURING:
        if (m_pipelineTimer.elapsed() > CAPTURE_TIMEOUT_MS) {
            emit faultAlert("[超时] 拍照超时, 跳过当前工件");
            setState(WpState::TIMEOUT);
            QTimer::singleShot(500, this, [this]() {
                if (m_state == WpState::TIMEOUT) setState(WpState::IDLE);
            });
        }
        return;
    case WpState::INFERRING:
        if (m_pipelineTimer.elapsed() > INFER_TIMEOUT_MS) {
            emit faultAlert("[超时] 推理超时, 跳过当前工件");
            setState(WpState::TIMEOUT);
            QTimer::singleShot(500, this, [this]() {
                if (m_state == WpState::TIMEOUT) setState(WpState::IDLE);
            });
        }
        return;
    // Audit Fix: [P1-10] REJECTING状态超时保护，防止舵机卡死/串口超时导致状态机永久卡死
    case WpState::REJECTING:
        if (m_pipelineTimer.elapsed() > REJECT_TIMEOUT_MS) {
            emit faultAlert("[超时] 剔除操作超时, 强制复位到IDLE");
            setState(WpState::TIMEOUT);
            QTimer::singleShot(500, this, [this]() {
                if (m_state == WpState::TIMEOUT) setState(WpState::IDLE);
            });
        }
        return;
    case WpState::EMERGENCY:
    case WpState::COMM_FAULT:
    case WpState::TIMEOUT:
    case WpState::IDLE:
    case WpState::WORKPIECE_DETECTED:
    case WpState::DONE:
        break;
    }

    if (m_state != WpState::IDLE) return;

    auto& sp = SerialPeripheralCtrl::instance();
    if (!sp.isInited() || !sp.isStmOnline()) {
        /* P0-3: STM32离线降级 → 定时触发全帧推理 */
        m_fallbackFrameInterval++;
        if (m_fallbackFrameInterval >= 20) {  /* 2秒一次全帧推理 */
            m_fallbackFrameInterval = 0;
            if (!isDuplicateTrigger()) {
                m_lastDetectionMs = QDateTime::currentMSecsSinceEpoch();
                m_pipelineTimer.start();
                setState(WpState::WORKPIECE_DETECTED);
                doCapture();
            }
        }
        return;
    }
    m_fallbackFrameInterval = 0;

    float lux; int bri, cnt;
    if (sp.getSensorData(lux, bri, cnt)) {
        m_lastLux = lux;
        if (m_lastSlotCount > 0 && cnt != m_lastSlotCount + 1
            && cnt != m_lastSlotCount) {
            if (m_visualCount > 0 && abs(cnt - m_visualCount) > 2) {
                emit duplicateDetected(
                    QString("计数校验异常: 槽型=%1, 视觉=%2")
                    .arg(cnt).arg(m_visualCount));
            }
        }
    }
}

void WorkpieceStateMachine::onFrameReady() {
    /* 修复P0-5：仅在状态检查+防重复检测期间持锁，释放后再调用setState避免递归死锁 */
    {
        QMutexLocker lock(&m_stateMutex);
        if (m_state != WpState::IDLE) return;
        if (isDuplicateTrigger()) return;
        m_lastDetectionMs = QDateTime::currentMSecsSinceEpoch();
    }
    m_pipelineTimer.start();
    setState(WpState::WORKPIECE_DETECTED);
    doCapture();
}

void WorkpieceStateMachine::doCapture() {
    setState(WpState::CAPTURING);
    auto& sp = SerialPeripheralCtrl::instance();

    if (m_lastLux < 50.0f && sp.isInited() && sp.isStmOnline()) {
        sp.setLightManual(100);
        emit logMessage(QString("[补光] 光照%.1flx, 开启全亮补光").arg(m_lastLux));
    }
    emit triggerCapture();
}

void WorkpieceStateMachine::onInferenceDone(int defectLevel) {
    /* P0-3: 异常状态下拒绝处理推理结果 */
    if (m_state == WpState::EMERGENCY || m_state == WpState::TIMEOUT) {
        return;
    }
    if (m_state != WpState::CAPTURING && m_state != WpState::INFERRING) {
        if (m_state == WpState::IDLE) {
            setState(WpState::CAPTURING);
        } else {
            return;
        }
    }
    setState(WpState::INFERRING);
    m_visualCount++;
    doReject(defectLevel);
}

void WorkpieceStateMachine::doReject(int level) {
    setState(WpState::REJECTING);
    auto& sp = SerialPeripheralCtrl::instance();

    /* P0-3: 节拍计时日志(每5秒最多输出一次) */
    static qint64 s_lastRejectLogMs = 0;
    qint64 now = QDateTime::currentMSecsSinceEpoch();
    bool shouldLog = (now - s_lastRejectLogMs) > 5000;

    /* P0-3: STM32离线时跳过外设控制 */
    bool stmAvailable = sp.isInited() && sp.isStmOnline();

    if (level == 0) {
        m_goodCount++;
        if (stmAvailable) {
            sp.setMosfetIO(3, true);  /* 绿灯指示良品 */
        }
        if (shouldLog) {
            emit logMessage(QString("[剔除] 良品 +%1, 良率: %2%, 节拍: %3ms")
                .arg(m_goodCount).arg(yieldRate(), 0, 'f', 1)
                .arg(m_pipelineTimer.elapsed()));
            s_lastRejectLogMs = now;
        }
    } else {
        if (stmAvailable) {
            sp.rejectByLevel(level);
            sp.setMosfetIO(4, true);  /* 红灯指示缺陷 */
        } else {
            emit logMessage(QString("[剔除] STM32离线, 跳过外设剔除 L%1").arg(level));
        }
        if (shouldLog) {
            emit logMessage(QString("[剔除] 缺陷L%1, 累计: %2件, 良率: %3%, 节拍: %4ms")
                .arg(level).arg(m_totalCount - m_goodCount + 1)
                .arg(yieldRate(), 0, 'f', 1)
                .arg(m_pipelineTimer.elapsed()));
            s_lastRejectLogMs = now;
        }
    }
    m_totalCount++;

    /* P0-3: 记录全链路耗时 */
    m_lastPipelineMs = m_pipelineTimer.elapsed();
    emit statsUpdated(m_totalCount, m_goodCount, yieldRate());

    QTimer::singleShot(500, this, [this]() {
        auto& sp = SerialPeripheralCtrl::instance();
        if (sp.isInited() && sp.isStmOnline()) {
            sp.setMosfetAllOff();
            sp.setLightAuto();
        }
        setState(WpState::IDLE);
    });
}

void WorkpieceStateMachine::checkWorkpiece() {
    /* 兼容旧接口, 由UI层调用 */
}
