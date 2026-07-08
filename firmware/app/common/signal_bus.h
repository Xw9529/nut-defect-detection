#ifndef SIGNAL_BUS_H
#define SIGNAL_BUS_H

// =====================================================================
// signal_bus.h — 全局信号总线（Layer 1 Q_OBJECT 单例）
//
// 三层解耦规范：本头文件仅引入 Qt 头 + enum_types.h（纯枚举，零STL依赖）。
// 所有自定义结构体信号参数统一使用 QByteArray 序列化字节流传递。
// =====================================================================

#include <QObject>
#include <QImage>
#include <QByteArray>
#include "common/enum_types.h"

// 前向声明（完整定义在 data_structs.h，仅供 .cpp 发射端使用）
struct DefectRecord;
struct PerformanceStats;
struct ROIConfig;
struct DetectionBox;

class SignalBus : public QObject {
    Q_OBJECT
public:
    static SignalBus& instance() {
        static SignalBus bus;
        return bus;
    }

    // 禁用拷贝
    SignalBus(const SignalBus&) = delete;
    SignalBus& operator=(const SignalBus&) = delete;

signals:
    // ==================== 视频流信号 ====================
    void sigOriginalFrameReady(const QImage& frame);
    // 检测结果帧 + 序列化检测框列表
    void sigResultFrameReady(const QImage& frame, const QByteArray& resultsData);

    // ==================== 算法业务信号 ====================
    // 缺陷记录序列化为 QByteArray 传递
    void sigDefectDetected(const QByteArray& recordData);
    void sigDefectCountUpdated(int todayCount, int totalCount);  // Audit Fix: [C-1] 参数顺序与emit侧对齐(today在前,total在后)
    // Audit Fix: [L-3] 注意: sigDefectCountUpdated(SignalBus) 和 PostprocessThread::defectCountUpdated
    //   是两个独立信号源,UI层需确认监听正确信号. 推荐统一使用SignalBus全局信号.
    // 性能统计数据序列化为 QByteArray 传递
    void sigFpsStatsUpdated(const QByteArray& statsData);

    // ==================== 系统状态信号 ====================
    void sigCameraStatusChanged(bool isConnected, const QString& msg);
    void sigModelStatusChanged(bool isLoaded, const QString& msg);
    void sigSystemWarning(int code, const QString& msg);
    void sigTemperatureUpdated(float cpuTemp, float npuTemp);
    void sigScheduleModeChanged(ScheduleMode mode);

    // ==================== 配置变更信号 ====================
    // ROI配置序列化为 QByteArray 传递
    void sigROIChanged(const QByteArray& roiData);
    void sigThresholdChanged(float confThreshold, float nmsThreshold);

    // ==================== 告警信号 ====================
    void sigAlarmTriggered(DefectLevel level, const QString& desc);
    void sigAlarmStop();

    // ==================== 日志信号 ====================
    void sigLogUpdated(const QString& level, const QString& msg);

private:
    SignalBus(QObject *parent = nullptr);
};

#endif // SIGNAL_BUS_H
