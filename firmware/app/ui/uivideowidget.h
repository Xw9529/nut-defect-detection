#ifndef UIVIDEOWIDGET_H
#define UIVIDEOWIDGET_H

#include <QWidget>
#include <QTabWidget>
#include <QLabel>
#include <QPushButton>
#include <QTimer>
#include <QTextEdit>
#include <QImage>
#include <QTime>
#include <QByteArray>
#include <QCheckBox>
#include <QSpinBox>
#include <QComboBox>
#include <QVector>
#include <QSet>              // [Fix B3] track ID去重集合
#include <QFile>
#include "common/enum_types.h"
#include "common/shared_buffer.h"
#include "common/data_structs.h"

// ===== 前向声明 =====
class VideoWidget;
class MonitorPage;
class HistoryPage;
class SettingsPage;
class CameraThread;
class PreprocessThread;
class DetectionThread;
class PostprocessThread;
class ThermalMonitor;
class WorkpieceStateMachine;

/* 【竞赛加分1.2】性能埋点数据结构 */
struct PerfTrace {
    qint64 captureUs;     /* 抓帧耗时(us) */
    qint64 preprocessUs;  /* 预处理耗时(us) */
    qint64 inferUs;       /* 推理耗时(us) */
    qint64 postprocessUs; /* 后处理耗时(us) */
    qint64 rejectUs;      /* 剔除耗时(us) */
    qint64 totalUs;       /* 总耗时(us) */
    qint64 timestamp;     /* 记录时间 */
};

class Widget : public QWidget {
    Q_OBJECT
public:
    explicit Widget(QWidget *parent = nullptr);
    ~Widget() override;

private slots:
    void onStartBtnClicked();
    void onStopBtnClicked();
    void updateFps();
    void onDetectionResult(const QImage& frame, const QByteArray& resultsData);
    void onCameraStatusChanged(bool connected, const QString& msg);
    void onModelStatusChanged(bool loaded, const QString& msg);
    void onErrorOccurred(const QString& errorMsg);
    void onLogReceived(const QString& msg);
    void onTemperatureUpdated(float cpuTemp, float npuTemp);
    void onScheduleModeChanged(ScheduleMode mode);
    void onDefectCountUpdated(int totalCount);
    void onAlarmTriggered(DefectLevel level);
    void onInsertDefectRecord(const QByteArray& recordData, const QString& imagePath);
    void onStatsUpdated(int total, int good, float rate);

    /* 【竞赛加分1.1】演示模式 */
    void onDemoToggled(bool enabled);
    void onDemoCycle();

    /* 【竞赛加分1.3】故障模拟 */
    void onFaultSimulate(int faultType);

    /* 【竞赛加分1.4】导出CSV */
    void onExportCSV();

private:
    void setupUi();
    void startDetection();
    void stopDetection();
    void resetUi();
    void initStateMachine();

    /* 【竞赛加分1.1】演示模式辅助 */
    void demoSimulateWorkpieceArrival();
    void demoSimulateDefect();

    /* 【竞赛加分1.2】性能面板 */
    void updatePerfPanel(const PerfTrace& trace);
    void readNpuUsage();

    /* 【竞赛加分1.3】故障模拟面板 */
    QWidget* createFaultPanel();

    /* 【竞赛加分1.4】导出CSV */
    bool exportToCSV(const QString& filePath);

    // ========== UI组件 ==========
    QTabWidget* tab_widget_;
    VideoWidget* video_widget_;
    MonitorPage* monitor_page_;
    HistoryPage* history_page_;
    SettingsPage* settings_page_;

    QTextEdit* log_edit_;
    QLabel* fps_label_;
    QLabel* status_label_;
    QLabel* status_led_;
    QLabel* defect_count_label_;
    QLabel* alert_banner_;
    QTimer*  alert_timer_;
    QLabel* camera_status_label_;
    QLabel* runtime_label_;
    QLabel* ppMsLabel_;
    QLabel* inferMsLabel_;
    QLabel* postMsLabel_;
    QLabel* yield_label_;
    QLabel* total_count_label_;
    QTime   detection_start_time_;

    /* 【竞赛加分1.2】性能面板标签 */
    QLabel* avg_latency_label_;    /* 平均检测耗时 */
    QLabel* npu_usage_label_;      /* NPU占用率 */
    QLabel* throughput_label_;     /* 流水线节拍(件/分钟) */
    QTimer* perf_panel_timer_;     /* 性能面板刷新定时器 */
    QVector<PerfTrace> perf_history_; /* 最近100条性能记录 */
    int perf_history_idx_ = 0;

    /* 【竞赛加分1.1】演示模式控件 */
    QCheckBox* demo_checkbox_;
    QSpinBox*  demo_interval_spin_; /* 演示间隔(秒) */
    QTimer*    demo_timer_;
    int        demo_cycle_count_ = 0;

    /* 【竞赛加分1.3】故障模拟状态 */
    bool fault_stm32_offline_   = false;
    bool fault_sensor_fault_    = false;
    bool fault_light_fault_     = false;
    bool fault_infer_fault_     = false;
    QLabel* fault_status_label_;

    // 30帧滑动平均
    static constexpr int PERF_WINDOW = 30;
    int   perfIdx_ = 0;
    float ppBuf_[PERF_WINDOW]   = {};
    float inferBuf_[PERF_WINDOW]= {};
    float postBuf_[PERF_WINDOW] = {};
    void onPreprocessMs(float ms);
    void onInferMs(float pre, float infer, float post);
    void onPostprocessMs(float ms);
    QPushButton* start_btn_;
    QPushButton* stop_btn_;
    QTimer* fps_timer_;

    // 线程对象
    CameraThread* camera_thread_ = nullptr;
    PreprocessThread* preprocess_thread_ = nullptr;
    DetectionThread* detection_thread_ = nullptr;
    PostprocessThread* postprocess_thread_ = nullptr;
    ThermalMonitor* thermal_monitor_ = nullptr;
    WorkpieceStateMachine* state_machine_ = nullptr;
    // [Fix S-10] NPU sysfs文件描述符缓存，避免readNpuUsage()每秒open/close
    QFile* m_npuFreqFile = nullptr;
    QFile* m_npuLoadFile = nullptr;

    SharedBuffer<FramePackage> buffer_cap_to_pre_{5};
    SharedBuffer<FramePackage> buffer_pre_to_infer_{3};
    SharedBuffer<FramePackage> buffer_infer_to_post_{3};

    // 状态变量
    bool is_detecting_ = false;
    int frame_count_ = 0;
    int total_defect_count_ = 0;
    QSet<int> saved_track_ids_;          // [Fix B3] 成员变量替代static, 重启时清零
    int insert_count_ = 0;               // [Fix B3] 配合saved_track_ids_的计数
    QImage last_frame_;
    qint64 last_capture_us_ = 0;
    qint64 last_reject_start_us_ = 0;

    ScheduleMode current_mode_ = ScheduleMode::PERFORMANCE;
    int total_detected_count_ = 0;   /* 总检测数(含良品) */
    int good_count_ = 0;             /* 良品数 */

    // [Fault2-Fix] 工件到位触发时间戳(ms), 用于缩减自由运行模式下的onInferenceDone节流
    qint64 m_lastTriggerCaptureMs = 0;

    // [Fault2-Fix] 工件到位标志（与PostprocessThread::workpiece_present_语义一致）
    //   默认true(常开)：自由运行模式持续检测
    //   STM32集成后由triggerCapture→true, 工件处理完成后→false
    bool m_workpiecePresent = true;

    // [Fault2-Fix] 待处理触发采集标志：triggerCapture置位→下一个onDetectionResult立即触发推理
    bool m_pendingTriggerCapture = false;

    // [R2-Mitigation] 舵机剔除冷却时间戳：防止状态机+告警双路径在同一次检测中重复触发舵机
    qint64 m_lastRejectMs = 0;
    static constexpr qint64 REJECT_COOLDOWN_MS = 800;  // 冷却期800ms
};

#endif // UIVIDEOWIDGET_H
