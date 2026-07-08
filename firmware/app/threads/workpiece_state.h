#ifndef WORKPIECE_STATE_H
#define WORKPIECE_STATE_H

#include <QObject>
#include <QTimer>
#include <QElapsedTimer>
#include <QMutex>        /* 修复P0-5：保护m_state等成员变量的跨线程访问 */

/* ================================================================
   workpiece_state.h — 工件流水线状态机 v3.0
   6状态: IDLE→DETECTED→CAPTURING→INFERRING→REJECTING→DONE
   新增异常状态: COMM_FAULT(通信故障), EMERGENCY(急停), TIMEOUT(超时)
   全链路计时: 工件到位→剔除完成 端到端耗时统计
   【P0-3】异常分支处理: 超时/通信失败/外设故障 不阻塞主线程
   ================================================================ */

class SerialPeripheralCtrl;

enum class WpState {
    IDLE,                /* 待机, 等待工件 */
    WORKPIECE_DETECTED,  /* 红外触发, 工件到位 */
    CAPTURING,           /* 触发抓帧 */
    INFERRING,           /* NPU推理中 */
    REJECTING,           /* 分级剔除 */
    DONE,                /* 完成, 更新计数 */
    /* P0-3 异常状态 */
    COMM_FAULT,          /* STM32通信离线, 降级为全帧推理 */
    TIMEOUT,             /* 推理超时, 跳过当前工件 */
    EMERGENCY            /* 急停激活, 暂停所有操作 */
};

class WorkpieceStateMachine : public QObject {
    Q_OBJECT
public:
    explicit WorkpieceStateMachine(QObject *parent = nullptr);

    void start();
    void stop();
    void onFrameReady();
    void onInferenceDone(int defectLevel);
    void checkWorkpiece();

    /* 国赛冲刺：加锁保护m_state读取，与setState()/onPollTimer()共用m_stateMutex */
    WpState currentState() const { QMutexLocker lock(&m_stateMutex); return m_state; }
    float   lastLux()      const { return m_lastLux; }
    int     totalCount()   const { return m_totalCount; }
    int     goodCount()    const { return m_goodCount; }
    float   yieldRate()    const { return m_totalCount>0
                                    ? (float)m_goodCount/(float)m_totalCount*100.0f : 0.0f; }
    /* P0-3: 最后完整流程耗时(ms) */
    qint64  lastPipelineMs() const { return m_lastPipelineMs; }

signals:
    void stateChanged(WpState state);
    void triggerCapture();
    void triggerReject(int level);
    void statsUpdated(int total, int good, float rate);
    void logMessage(const QString& msg);
    /* 【竞赛加分1.6】防重复检测告警 */
    void duplicateDetected(const QString& reason);
    /* P0-3: 异常状态通知 */
    void faultAlert(const QString& fault);

private slots:
    void onPollTimer();

private:
    void setState(WpState s);
    void doCapture();
    void doReject(int level);

    /* 【竞赛加分1.6】防重复检测 */
    bool isDuplicateTrigger();

    WpState m_state = WpState::IDLE;
    QTimer* m_pollTimer = nullptr;
    bool    m_running    = false;
    float   m_lastLux    = 0.0f;
    int     m_totalCount = 0;
    int     m_goodCount  = 0;
    int     m_fallbackFrameInterval = 0;

    /* 【竞赛加分1.6】防重复: 上次检测时间戳+最小间隔 */
    qint64  m_lastDetectionMs  = 0;
    int     m_minDetectionIntervalMs = 500;  /* 同一工件至少间隔500ms */
    int     m_lastSlotCount    = 0;          /* 上次槽型计数(二次校验) */
    int     m_visualCount      = 0;          /* 视觉检测计数 */

    /* P0-3: 全链路计时 */
    QElapsedTimer m_pipelineTimer;           /* 工件到位→剔除完成 计时器 */
    qint64  m_lastPipelineMs = 0;            /* 最后一轮完整流程耗时(ms) */

    /* P0-3: 超时保护 */
    static constexpr int CAPTURE_TIMEOUT_MS  = 3000;  /* 拍照超时 */
    static constexpr int INFER_TIMEOUT_MS    = 5000;  /* 推理超时 */
    static constexpr int REJECT_TIMEOUT_MS   = 2000;  /* 剔除超时 */

    /* 修复P0-5：保护m_state等成员变量的跨线程访问，与onPollTimer()/setState()共用 */
    mutable QMutex m_stateMutex;
};

#endif
