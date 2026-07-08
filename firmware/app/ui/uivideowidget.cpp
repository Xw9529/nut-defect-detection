/* 【竞赛加分】综合增强:
 *   1.1 一键演示模式(自动循环模拟完整流水线)
 *   1.2 性能埋点与实时看板(平均耗时/NPU%/节拍)
 *   1.3 故障降级演示(一键模拟4种故障→自动降级)
 *   1.4 检测结果CSV一键导出
 *   1.5 分级声光告警(BUZZER:PATTERN联动)
 *   1.6 防重复检测(工件停留时长判断+槽型计数校验)
 */
#include "uivideowidget.h"

#include "videowidget.h"
#include "threads/camerathread.h"
#include "threads/preprocess_thread.h"
#include "threads/detectionthread.h"
#include "threads/postprocess_thread.h"
#include "threads/workpiece_state.h"
#include "utils/thermal_monitor.h"
#include "utils/serial_peripheral_ctrl.h"
#include "ui/monitor_page.h"
#include "ui/history_page.h"
#include "ui/settings_page.h"
#include "engine/yolov8.h"      /* P0: init_per_class_thresholds */
#include "common/data_structs.h"
#include "common/shared_buffer.h"
#include "common/signal_bus.h"
#include "common/serialization_utils.h"
#include "utils/config_manager.h"
#include "utils/logger.h"
#include "utils/db_manager.h"
#include <QProcess>           /* P0: 紧急复位脚本调用 */

#include <QDebug>
#include <QMessageBox>
#include <QDateTime>
#include <QSet>
#include <QDir>
#include <QThread>
#include <QEventLoop>        // [BuildFix] 编译错误修复: QEventLoop未声明
#include <QPointer>
#include <QFileDialog>
#include <QTextStream>
#include <QFile>
#include <QGroupBox>
#include <QVBoxLayout>
#include <QHBoxLayout>

/* ================================================================
   构造函数
   ================================================================ */
Widget::Widget(QWidget *parent) : QWidget(parent) {
    setupUi();

    log_edit_->document()->setMaximumBlockCount(2000);
    fps_timer_ = new QTimer(this);
    connect(fps_timer_, &QTimer::timeout, this, &Widget::updateFps);

    thermal_monitor_ = new ThermalMonitor(this);
    connect(thermal_monitor_, &ThermalMonitor::temperatureUpdated,
            this, &Widget::onTemperatureUpdated);
    connect(thermal_monitor_, &ThermalMonitor::scheduleModeChanged,
            this, &Widget::onScheduleModeChanged);

    /* 性能面板刷新定时器(1秒) */
    perf_panel_timer_ = new QTimer(this);
    connect(perf_panel_timer_, &QTimer::timeout, [this]() { readNpuUsage(); });

    // 连接全局信号
    // Audit Fix: [P1-2] 全部SignalBus连接添加Qt::QueuedConnection，
    //   防止信号从worker线程发射时lambda在worker线程执行GUI操作(monitor_page_/log_edit_等)
    connect(&SignalBus::instance(), &SignalBus::sigLogUpdated,
            this,
            [this](const QString& level, const QString& msg) {
                Q_UNUSED(level) onLogReceived(msg);
            }, Qt::QueuedConnection); // Audit Fix: [P1-2]
    connect(&SignalBus::instance(), &SignalBus::sigTemperatureUpdated,
            this, &Widget::onTemperatureUpdated, Qt::QueuedConnection); // Audit Fix: [P1-2]
    connect(&SignalBus::instance(), &SignalBus::sigDefectCountUpdated,
            this,
            [this](int totalCount, int todayCount) {
                Q_UNUSED(todayCount) onDefectCountUpdated(totalCount);
            }, Qt::QueuedConnection); // Audit Fix: [P1-2]
    connect(&SignalBus::instance(), &SignalBus::sigAlarmTriggered,
            this, &Widget::onAlarmTriggered, Qt::QueuedConnection); // Audit Fix: [P1-2]
    connect(&SignalBus::instance(), &SignalBus::sigFpsStatsUpdated,
            this,
            [this](const QByteArray& statsData) {
                PerformanceStats stats = bytesToPerfStats(statsData);
                monitor_page_->updateStats(perfStatsToBytes(stats));
            }, Qt::QueuedConnection); // Audit Fix: [P1-2]

    // [FaultFix] P0-3: 检查串口初始化返回值，失败时输出ERROR日志辅助排障
    {
        bool spInitOk = SerialPeripheralCtrl::instance().init();
        if (!spInitOk) {
            qCritical() << "[系统] SerialPeripheralCtrl 初始化失败! 舵机/LED/蜂鸣器外设不可用";
            qCritical() << "  → 排查: ls /dev/ttyS* 确认串口设备节点是否存在";
            qCritical() << "  → 排查: 检查 config/peripheral_config.ini 中的 Serial/Port 配置";
            qCritical() << "  → 当前降级为纯视觉检测模式(无外设联动)";
        }
    }
    initStateMachine();

    resetUi();
    onLogReceived("[系统] 工业缺陷检测系统 v2.1 启动完成");
}

Widget::~Widget() {
    /* 修复P1-4：断开所有SignalBus连接，防止lambda捕获this在Widget销毁后悬空。
     *   SignalBus是单例生命周期长于Widget，不显式断开会导致sigLogUpdated/
     *   sigDefectCountUpdated等lambda中捕获的this变为悬空指针→段错误。 */
    SignalBus::instance().disconnect(this);
    stopDetection();
}

/* ================================================================
   状态机初始化
   ================================================================ */
void Widget::initStateMachine() {
    state_machine_ = new WorkpieceStateMachine(this);
    connect(state_machine_, &WorkpieceStateMachine::logMessage,
            this, &Widget::onLogReceived, Qt::QueuedConnection);
    connect(state_machine_, &WorkpieceStateMachine::statsUpdated,
            this, &Widget::onStatsUpdated, Qt::QueuedConnection);
    /* 【竞赛加分1.6】防重复检测校验 */
    connect(state_machine_, &WorkpieceStateMachine::duplicateDetected,
            this, [this](const QString& reason) {
        onLogReceived("[防重复] " + reason);
    });

    // [Fault2-Fix] triggerCapture → 工件到位时触发单次检测
    //   完整链路: STM32工件到位信号 → WorkpieceStateMachine::doCapture()
    //   → emit triggerCapture() → 此处设置帧时间戳+待处理标志
    //   → 下一个onDetectionResult立即绕过节流 → 状态机onInferenceDone → 剔除
    connect(state_machine_, &WorkpieceStateMachine::triggerCapture,
            this, [this]() {
        qint64 now = QDateTime::currentMSecsSinceEpoch();

        // [Fault2-Fix] 步骤1: 记录工件到位时间戳（供节流逻辑500ms免节流窗口）
        m_lastTriggerCaptureMs = now;

        // [Fault2-Fix] 步骤2: 置位待处理标志（下一帧检测结果强制绕过节流，立即通知状态机）
        m_pendingTriggerCapture = true;

        // [Fault2-Fix] 步骤3: 设置工件到位标志（与PostprocessThread::workpiece_present_语义对齐）
        m_workpiecePresent = true;

        // [Fault2-Fix] 记录采集触发事件与时间戳
        onLogReceived(QString("[工件] 到位信号触发单次检测 | "
                              "时间戳=%1 | pendingCapture=1 | workpiecePresent=1")
            .arg(now));

        qDebug() << "[采集] 工件到位, 触发单次检测"
                 << "| 时间戳:" << now
                 << "| 下一帧将免节流通知状态机"
                 << "| 500ms免节流窗口已开启";
    }, Qt::QueuedConnection);

    // [Fault2-Fix] 连接 triggerReject → 补齐分级剔除链路（原信号无接收者）
    connect(state_machine_, &WorkpieceStateMachine::triggerReject,
            this, [this](int level) {
        // [R2-Mitigation] 舵机冷却期互斥：防止状态机+告警双路径重复触发
        qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (now - m_lastRejectMs < REJECT_COOLDOWN_MS) {
            onLogReceived(QString("[剔除] 冷却期内(%1ms), 跳过状态机重复触发 L%2")
                .arg(REJECT_COOLDOWN_MS).arg(level));
            return;
        }
        m_lastRejectMs = now;

        auto& sp = SerialPeripheralCtrl::instance();
        if (sp.isInited() && sp.isStmOnline()) {
            sp.rejectByLevel(level);
            onLogReceived(QString("[剔除] 状态机触发 L%1 舵机动作").arg(level));
        } else {
            onLogReceived(QString("[剔除] STM32离线, 跳过 L%1 舵机动作").arg(level));
        }
    }, Qt::QueuedConnection);
}

/* ================================================================
   UI构建 (含新增的演示/性能/故障面板)
   ================================================================ */
void Widget::setupUi() {
    setWindowTitle("工业缺陷检测系统 - RK3588 v2.1");
    setStyleSheet("QWidget { background-color: #F5F5F5; font-family: 'Microsoft YaHei'; }");

    /* ---- 告警横幅 ---- */
    alert_banner_ = new QLabel();
    alert_banner_->setAlignment(Qt::AlignCenter);
    alert_banner_->setStyleSheet(
        "background:#DC143C; color:#fff; font-size:12px; font-weight:bold; "
        "padding:3px; border-radius:3px;");
    alert_banner_->setVisible(false);
    alert_timer_ = new QTimer(this); alert_timer_->setSingleShot(true);
    connect(alert_timer_, &QTimer::timeout, [this]() {
        alert_banner_->setVisible(false);
        status_led_->setStyleSheet(
            "background-color:#2E8B57; border-radius:8px; border:1px solid #228B22;");
    });

    QVBoxLayout* main_layout = new QVBoxLayout(this);
    main_layout->setContentsMargins(2, 2, 2, 2);
    main_layout->setSpacing(2);
    main_layout->addWidget(alert_banner_);

    /* ---- 顶部状态栏(含【竞赛加分1.2】性能面板标签) ---- */
    QHBoxLayout* status_bar = new QHBoxLayout();
    status_bar->setSpacing(6);

    status_label_ = new QLabel("状态：已停止");
    status_label_->setStyleSheet("font-size: 11px; font-weight: bold; color: #666;");
    status_led_ = new QLabel(); status_led_->setFixedSize(10, 10);
    status_led_->setStyleSheet("background-color:#999; border-radius:8px; border:1px solid #666;");
    fps_label_ = new QLabel("FPS: 0");
    defect_count_label_ = new QLabel("缺陷: 0");
    camera_status_label_ = new QLabel("CAM: --");
    runtime_label_ = new QLabel("运行: --");
    runtime_label_->setStyleSheet("font-size: 11px; color: #4169E1; font-weight: bold;");
    yield_label_ = new QLabel("良率: --");
    yield_label_->setStyleSheet("font-size: 11px; color: #2E8B57; font-weight: bold;");
    total_count_label_ = new QLabel("总数: 0");
    total_count_label_->setStyleSheet("font-size: 11px; color: #333;");

    /* 【竞赛加分1.2】性能面板: 平均耗时/NPU/节拍 */
    avg_latency_label_ = new QLabel("耗时: --ms");
    avg_latency_label_->setStyleSheet("font-size: 11px; color: #8B4513; font-weight: bold;");
    npu_usage_label_ = new QLabel("NPU: --%");
    npu_usage_label_->setStyleSheet("font-size: 11px; color: #6A5ACD; font-weight: bold;");
    throughput_label_ = new QLabel("节拍: --件/分");
    throughput_label_->setStyleSheet("font-size: 11px; color: #2E8B57; font-weight: bold;");

    /* 【竞赛加分1.3】降级状态标签 */
    fault_status_label_ = new QLabel();
    fault_status_label_->setStyleSheet("font-size: 11px; color: #DC143C; font-weight: bold;");

    ppMsLabel_   = new QLabel("预处理: --ms");
    inferMsLabel_= new QLabel("推理: --ms");
    postMsLabel_ = new QLabel("后处理: --ms");
    ppMsLabel_->setStyleSheet("font-size: 11px; color: #888;");
    inferMsLabel_->setStyleSheet("font-size: 11px; color: #888;");
    postMsLabel_->setStyleSheet("font-size: 11px; color: #888;");

    status_bar->addWidget(status_label_);
    status_bar->addWidget(status_led_);
    status_bar->addWidget(fps_label_);
    status_bar->addWidget(avg_latency_label_);
    status_bar->addWidget(npu_usage_label_);
    status_bar->addWidget(throughput_label_);
    status_bar->addWidget(ppMsLabel_);
    status_bar->addWidget(inferMsLabel_);
    status_bar->addWidget(postMsLabel_);
    status_bar->addWidget(defect_count_label_);
    status_bar->addWidget(yield_label_);
    status_bar->addWidget(total_count_label_);
    status_bar->addWidget(camera_status_label_);
    status_bar->addWidget(runtime_label_);
    status_bar->addWidget(fault_status_label_);

    /* P0: 紧急复位按钮 — 一键恢复系统到正常检测状态 */
    QPushButton* emergency_reset_btn = new QPushButton("紧急复位");
    emergency_reset_btn->setStyleSheet(
        "QPushButton { padding: 3px 8px; background-color: #DC143C; color: white; "
        "border-radius: 4px; font-size: 11px; font-weight: bold; } "
        "QPushButton:hover { background-color: #FF4444; }"
        "QPushButton:disabled { background-color: #888; color: #ccc; }");
    emergency_reset_btn->setToolTip("一键复位: 停止服务→清理内存→复位STM32→重启→校验状态(≤15秒)");
    connect(emergency_reset_btn, &QPushButton::clicked, this, [this, emergency_reset_btn]() {
        /* P0 B5修复: 异步执行复位脚本, 不阻塞UI线程 */
        emergency_reset_btn->setEnabled(false);
        emergency_reset_btn->setText("复位中...");
        onLogReceived("[复位] 紧急复位开始, 请稍候...");

        QProcess* proc = new QProcess(this);
        proc->setProcessChannelMode(QProcess::ForwardedChannels);
        QObject::connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
                         this, [this, emergency_reset_btn, proc](int exitCode, QProcess::ExitStatus) {
            emergency_reset_btn->setEnabled(true);
            emergency_reset_btn->setText("紧急复位");
            if (exitCode == 0) {
                onLogReceived("[复位] 紧急复位完成, 系统已恢复");
                fault_status_label_->setText("");
                SerialPeripheralCtrl::instance().init();
            } else {
                onLogReceived(QString("[复位] 紧急复位失败, 返回码: %1").arg(exitCode));
                fault_status_label_->setText("[复位] 失败, 请检查硬件");
            }
            proc->deleteLater();
        });
        // [FIX] QProcess::start(command-string) 在 Qt6 已移除、Qt5.15 已标记废弃。
        //       改用 start(program, QStringList()) 跨 Qt5/Qt6 兼容，语义等价
        //       （脚本路径可直接执行，不需要 shell 解析）。
        proc->start(QString("/opt/defect-detection/scripts/demo_recover.sh"), QStringList());
    });
    status_bar->addWidget(emergency_reset_btn);

    status_bar->addStretch();
    main_layout->addLayout(status_bar);

    /* ---- 主体: Tab + 日志 ---- */
    QHBoxLayout* content_layout = new QHBoxLayout();
    content_layout->setSpacing(4);

    tab_widget_ = new QTabWidget();
    tab_widget_->setStyleSheet("QTabWidget::pane { border: 1px solid #ddd; background: white; } "
        "QTabBar::tab { padding: 3px 6px; background: #E0E0E0; } "
        "QTabBar::tab:selected { background: white; font-weight: bold; }");

    /* -- Tab1: 实时检测 -- */
    QWidget* detect_page = new QWidget();
    QVBoxLayout* detect_layout = new QVBoxLayout(detect_page);
    detect_layout->setContentsMargins(1, 1, 1, 1);
    video_widget_ = new VideoWidget();
    video_widget_->setMinimumSize(500, 280);
    detect_layout->addWidget(video_widget_, 1);

    /* 底部控制栏: 按钮 + 演示控件 + 导出 */
    QHBoxLayout* ctrl_layout = new QHBoxLayout();
    start_btn_ = new QPushButton("开始检测");
    stop_btn_ = new QPushButton("停止检测");
    stop_btn_->setEnabled(false);
    start_btn_->setMinimumSize(100, 30); stop_btn_->setMinimumSize(100, 30);
    start_btn_->setStyleSheet(R"(
        QPushButton { background-color: #2E8B57; color: white; border-radius: 6px; font-size:13px; font-weight:bold; }
        QPushButton:hover { background-color: #3CB371; }
        QPushButton:disabled { background-color: #CCC; }
    )");
    stop_btn_->setStyleSheet(R"(
        QPushButton { background-color: #DC143C; color: white; border-radius: 6px; font-size:13px; font-weight:bold; }
        QPushButton:hover { background-color: #FF6347; }
        QPushButton:disabled { background-color: #CCC; }
    )");

    /* 【竞赛加分1.1】演示模式控件 */
    demo_checkbox_ = new QCheckBox("自动演示");
    demo_checkbox_->setStyleSheet("font-size: 12px; font-weight: bold;");
    demo_interval_spin_ = new QSpinBox();
    demo_interval_spin_->setRange(1, 30);
    demo_interval_spin_->setValue(3);
    demo_interval_spin_->setSuffix(" 秒/件");
    demo_interval_spin_->setFixedWidth(80);
    demo_timer_ = new QTimer(this);
    connect(demo_checkbox_, &QCheckBox::toggled, this, &Widget::onDemoToggled);
    connect(demo_timer_, &QTimer::timeout, this, &Widget::onDemoCycle);

    /* 【竞赛加分1.4】导出CSV按钮 */
    QPushButton* export_btn = new QPushButton("导出CSV");
    export_btn->setStyleSheet("QPushButton { background-color: #4169E1; color: white; "
        "border-radius: 6px; font-size:12px; font-weight:bold; padding: 4px 10px; } "
        "QPushButton:hover { background-color: #6495ED; }");
    connect(export_btn, &QPushButton::clicked, this, &Widget::onExportCSV);

    ctrl_layout->addStretch();
    ctrl_layout->addWidget(demo_checkbox_);
    ctrl_layout->addWidget(demo_interval_spin_);
    ctrl_layout->addSpacing(12);
    ctrl_layout->addWidget(export_btn);
    ctrl_layout->addSpacing(12);
    ctrl_layout->addWidget(start_btn_);
    ctrl_layout->addSpacing(12);
    ctrl_layout->addWidget(stop_btn_);
    ctrl_layout->addStretch();
    detect_layout->addLayout(ctrl_layout);
    tab_widget_->addTab(detect_page, "实时检测");

    /* -- Tab2: 性能监控 -- */
    monitor_page_ = new MonitorPage();
    tab_widget_->addTab(monitor_page_, "性能监控");

    /* -- Tab3: 历史记录 -- */
    history_page_ = new HistoryPage();
    tab_widget_->addTab(history_page_, "历史记录");

    /* -- Tab4: 系统设置 -- */
    settings_page_ = new SettingsPage();
    tab_widget_->addTab(settings_page_, "系统设置");

    /* P0: 分类别阈值实时调节 → 直接调用yolov8后处理接口, 无需重启 */
    connect(settings_page_, &SettingsPage::perClassThresholdChanged,
            this, [](float scratch, float chip, float stain) {
#ifndef MOCK_MODE  // [Mock模式兼容] Mock 模式下阈值设置仅记录日志，无实际后处理管线
        init_per_class_thresholds(scratch, chip, stain);
#endif
        qDebug() << "[设置] 分类阈值实时更新 — scratch:" << scratch
                 << "chip:" << chip << "stain:" << stain;
    });

    /* -- 【竞赛加分1.3】Tab5: 故障模拟面板 -- */
    QWidget* fault_page = createFaultPanel();
    tab_widget_->addTab(fault_page, "故障模拟");

    content_layout->addWidget(tab_widget_, 1);

    /* 右侧日志面板 */
    QWidget* right_panel = new QWidget();
    right_panel->setFixedWidth(220);
    QVBoxLayout* right_layout = new QVBoxLayout(right_panel);
    right_layout->setSpacing(2);
    right_layout->setContentsMargins(0, 0, 0, 0);
    QLabel* log_title = new QLabel("运行日志");
    log_title->setStyleSheet("font-size: 12px; font-weight: bold; color: #333;");
    log_edit_ = new QTextEdit();
    log_edit_->setReadOnly(true);
    log_edit_->setStyleSheet("background-color: #FFFFFF; border: 1px solid #ddd; "
        "font-family: Consolas; font-size: 11px;");
    right_layout->addWidget(log_title);
    right_layout->addWidget(log_edit_, 1);
    content_layout->addWidget(right_panel);
    main_layout->addLayout(content_layout, 1);

    connect(start_btn_, &QPushButton::clicked, this, &Widget::onStartBtnClicked);
    connect(stop_btn_, &QPushButton::clicked, this, &Widget::onStopBtnClicked);
}

/* ================================================================
   【竞赛加分1.3】故障模拟面板
   ================================================================ */
QWidget* Widget::createFaultPanel() {
    QWidget* page = new QWidget();
    QVBoxLayout* lay = new QVBoxLayout(page);
    lay->setSpacing(10);
    lay->setContentsMargins(15, 15, 15, 15);

    QLabel* title = new QLabel("故障降级演示 — 模拟故障后系统自动切换降级模式");
    title->setStyleSheet("font-size: 14px; font-weight: bold; color: #333;");
    lay->addWidget(title);

    QLabel* hint = new QLabel("竞赛演示: 点击模拟故障→观察系统自动降级→评委直观感受鲁棒性");
    hint->setStyleSheet("font-size: 11px; color: #888; font-style: italic;");
    lay->addWidget(hint);

    /* 故障类型按钮 */
    auto addFaultBtn = [&](const QString& text, const QString& desc, int faultType, const QString& color) {
        QPushButton* btn = new QPushButton(text);
        btn->setStyleSheet(QString("QPushButton { background: %1; color: white; border-radius: 6px; "
            "font-size:13px; font-weight:bold; padding: 8px; } QPushButton:hover { opacity: 0.8; }").arg(color));
        QLabel* lbl = new QLabel(desc);
        lbl->setStyleSheet("font-size: 11px; color: #666; margin-bottom: 5px;");
        lay->addWidget(btn);
        lay->addWidget(lbl);
        connect(btn, &QPushButton::clicked, [this, faultType]() { onFaultSimulate(faultType); });
    };

    addFaultBtn("STM32 离线模拟", "断开STM32通信→降级为全帧推理+UI提示", 0, "#DC143C");
    addFaultBtn("传感器故障模拟", "BH1750/TCRT5000不可用→上次有效值兜底+标记FAULT", 1, "#FF8C00");
    addFaultBtn("补光系统故障", "MOSFET灯带不可用→使用环境光继续检测+告警不中断", 2, "#FFD700");
    addFaultBtn("推理异常模拟", "NPU连续3帧失败→降级为手动目检模式+弹窗提示", 3, "#8B0000");

    /* 恢复按钮 */
    QPushButton* restoreBtn = new QPushButton("恢复全部正常");
    restoreBtn->setStyleSheet("QPushButton { background: #2E8B57; color: white; border-radius: 6px; "
        "font-size:14px; font-weight:bold; padding: 10px; }");
    connect(restoreBtn, &QPushButton::clicked, [this]() {
        fault_stm32_offline_ = false;
        fault_sensor_fault_  = false;
        fault_light_fault_   = false;
        fault_infer_fault_   = false;
        fault_status_label_->setText("");
        onLogReceived("[故障模拟] 已恢复全部正常模式");
        /* 重连串口 */
        SerialPeripheralCtrl::instance().init();
    });
    lay->addSpacing(10);
    lay->addWidget(restoreBtn);
    lay->addStretch();

    return page;
}

/* ================================================================
   【竞赛加分1.3】故障模拟处理
   ================================================================ */
void Widget::onFaultSimulate(int faultType) {
    auto& sp = SerialPeripheralCtrl::instance();
    switch (faultType) {
    case 0: /* STM32离线 */
        fault_stm32_offline_ = true;
        sp.release();  /* 关闭串口 */
        fault_status_label_->setText("[降级] STM32离线 — 全帧推理模式");
        onLogReceived("[故障模拟] STM32离线: 已切换到全帧推理降级模式");
        break;
    case 1: /* 传感器故障 */
        fault_sensor_fault_ = true;
        fault_status_label_->setText("[降级] 传感器故障 — 使用缓存值兜底");
        onLogReceived("[故障模拟] 传感器故障: BH1750/TCRT5000使用上次有效值");
        break;
    case 2: /* 补光故障 */
        fault_light_fault_ = true;
        sp.setLightOff();
        fault_status_label_->setText("[降级] 补光故障 — 环境光检测");
        onLogReceived("[故障模拟] 补光故障: 灯带关闭, 使用环境光继续检测");
        break;
    case 3: /* 推理异常 */
        fault_infer_fault_ = true;
        fault_status_label_->setText("[降级] 推理异常 — 请切换手动目检");
        QMessageBox::warning(this, "模拟: 推理异常",
            "NPU推理连续失败, 系统已降级为手动目检模式。\n\n"
            "此为模拟演示, 点击确定恢复。");
        fault_infer_fault_ = false;
        fault_status_label_->setText("");
        break;
    }
}

/* ================================================================
   【竞赛加分1.1】演示模式
   ================================================================ */
void Widget::onDemoToggled(bool enabled) {
    if (enabled) {
        demo_cycle_count_ = 0;
        demo_timer_->start(demo_interval_spin_->value() * 1000);
        onLogReceived("[演示] 自动演示模式已开启, 间隔 "
                      + QString::number(demo_interval_spin_->value()) + "秒");
        if (!is_detecting_) {
            /* 自动启动检测 */
            onStartBtnClicked();
        }
    } else {
        demo_timer_->stop();
        onLogReceived("[演示] 自动演示模式已关闭");
    }
}

void Widget::onDemoCycle() {
    demo_cycle_count_++;
    /* 交替模拟: 正常品→一般缺陷→正常品→严重缺陷→正常品 */
    int phase = demo_cycle_count_ % 5;
    int simLevel = 0;  /* 0=正常, 1=一般, 2=严重 */
    QString phaseName;
    switch (phase) {
    case 0: simLevel = 0; phaseName = "正常品"; break;
    case 1: simLevel = 1; phaseName = "一般缺陷(划痕)"; break;
    case 2: simLevel = 0; phaseName = "正常品"; break;
    case 3: simLevel = 2; phaseName = "严重缺陷(缺口)"; break;
    case 4: simLevel = 0; phaseName = "正常品"; break;
    }

    /* 模拟工件到位 */
    onLogReceived(QString("[演示] #%1 模拟工件到位 → %2")
                  .arg(demo_cycle_count_).arg(phaseName));

    /* 通过状态机触发完整流水线 */
    if (state_machine_) {
        state_machine_->onInferenceDone(simLevel);
    }

    /* 更新UI状态 */
    status_label_->setText(QString("状态: 演示中(%1)").arg(phaseName));
}

/* ================================================================
   【竞赛加分1.4】导出CSV
   ================================================================ */
void Widget::onExportCSV() {
    QString defaultName = QString("defect_report_%1.csv")
        .arg(QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss"));
    QString filePath = QFileDialog::getSaveFileName(this, "导出检测报告",
        QDir::homePath() + "/" + defaultName, "CSV文件 (*.csv)");
    if (filePath.isEmpty()) return;

    if (exportToCSV(filePath)) {
        int total = state_machine_ ? state_machine_->totalCount() : 0;    // [Fix B1] 统一计数源
        int good  = state_machine_ ? state_machine_->goodCount() : 0;     // [Fix B1]
        onLogReceived("[导出] CSV报告已保存: " + filePath);
        QMessageBox::information(this, "导出成功",
            QString("检测报告已保存至:\n%1\n\n总检测: %2 | 良品: %3 | 良率: %4%")
            .arg(filePath).arg(total).arg(good)
            .arg(total > 0 ? QString::number(100.0 * good / total, 'f', 1) : "0.0"));
    } else {
        QMessageBox::warning(this, "导出失败", "无法写入文件: " + filePath);
    }
}

bool Widget::exportToCSV(const QString& filePath) {
    QFile file(filePath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) return false;

    QTextStream out(&file);
    /* UTF-8 BOM for Excel compatibility */
    out.setCodec("UTF-8");
    out << "\xEF\xBB\xBF";

    /* 表头 */
    out << "工业缺陷检测系统 v2.1 — 检测报告\n";
    out << "生成时间," << QDateTime::currentDateTime().toString("yyyy-MM-dd HH:mm:ss") << "\n";
    out << "运行时长,"
        << QString("%1秒").arg(detection_start_time_.secsTo(QTime::currentTime())) << "\n\n";

    /* 汇总统计 */
    out << "总检测数,良品数,缺陷数,良率(%)\n";
    int total = total_detected_count_;
    int good  = good_count_;
    int defect = total - good;
    float rate = total > 0 ? 100.0f * good / total : 0.0f;
    out << total << "," << good << "," << defect << ","
        << QString::number(rate, 'f', 1) << "%\n\n";

    /* 性能数据 */
    out << "平均检测耗时(ms),NPU占用率(%),流水线节拍(件/分钟)\n";
    /* 从最近性能记录计算平均值 */
    if (!perf_history_.isEmpty()) {
        qint64 sumTotal = 0;
        for (const auto& t : perf_history_) sumTotal += t.totalUs;
        float avgMs = sumTotal / 1000.0f / perf_history_.size();
        out << QString::number(avgMs, 'f', 1) << ",--,"
            << (perf_history_.size() > 0
                ? QString::number(60.0f * 1000000.0f / (sumTotal / perf_history_.size()), 'f', 1)
                : "--") << "\n\n";
    }

    /* 缺陷类型分布(从数据库查询) */
    out << "缺陷类型分布:\n";
    out << "类型,数量\n";
    /* 简单统计: 从最近记录中获取 */
    QMap<QString, int> typeCount;
    /* 这里需要从DBManager查询, 简化为标注 */
    out << "(从历史记录页查看详细分布)\n\n";

    out << "--- 报告结束 ---\n";
    file.close();
    return true;
}

/* ================================================================
   【竞赛加分1.2】性能面板更新
   ================================================================ */
void Widget::updatePerfPanel(const PerfTrace& trace) {
    /* 保存到环形历史缓冲(最近100条) */
    if (perf_history_.size() >= 100) {
        perf_history_.removeFirst();
    }
    perf_history_.append(trace);

    /* 计算平均值 */
    qint64 sumTotal = 0;
    for (const auto& t : perf_history_) sumTotal += t.totalUs;
    float avgMs = sumTotal / 1000.0f / perf_history_.size();

    avg_latency_label_->setText(QString("耗时: %1ms").arg(avgMs, 0, 'f', 1));
    /* 颜色: <50ms绿色, <100ms橙色, >100ms红色 */
    if (avgMs < 50.0f)
        avg_latency_label_->setStyleSheet("font-size:11px; color:#2E8B57; font-weight:bold;");
    else if (avgMs < 100.0f)
        avg_latency_label_->setStyleSheet("font-size:11px; color:#FF8C00; font-weight:bold;");
    else
        avg_latency_label_->setStyleSheet("font-size:11px; color:#DC143C; font-weight:bold;");

    /* 节拍计算: 件/分钟 */
    if (!perf_history_.isEmpty()) {
        float piecePerMin = 60.0f * 1000000.0f / (sumTotal / perf_history_.size());
        throughput_label_->setText(QString("节拍: %1件/分").arg(piecePerMin, 0, 'f', 1));
    }
}

/* 【竞赛加分1.2】读取NPU占用率(sysfs) */
void Widget::readNpuUsage() {
#ifdef __aarch64__
    // [Fix S-10] 缓存sysfs文件描述符，首次打开后复用，seek(0)重新读取
    if (!m_npuFreqFile) {
        m_npuFreqFile = new QFile("/sys/class/devfreq/fdab0000.npu/cur_freq", this);
        m_npuFreqFile->open(QIODevice::ReadOnly);
    }
    if (m_npuFreqFile && m_npuFreqFile->isOpen()) {
        m_npuFreqFile->seek(0);
        QString freq = QString::fromUtf8(m_npuFreqFile->readAll().trimmed());
        qint64 freqHz = freq.toLongLong();
        if (freqHz > 0) {
            float mhz = freqHz / 1000000.0f;
            npu_usage_label_->setText(QString("NPU: %1MHz").arg(mhz, 0, 'f', 0));
        }
    }
    /* 备选: 检查负载节点 */
    if (!m_npuLoadFile) {
        m_npuLoadFile = new QFile("/sys/class/devfreq/fdab0000.npu/load", this);
        m_npuLoadFile->open(QIODevice::ReadOnly);
    }
    if (m_npuLoadFile && m_npuLoadFile->isOpen()) {
        m_npuLoadFile->seek(0);
        QString load = QString::fromUtf8(m_npuLoadFile->readAll().trimmed());
        if (load.contains('@')) {
            QString pct = load.split('@').first();
            npu_usage_label_->setText(QString("NPU: %1%").arg(pct));
        }
    }
#else
    npu_usage_label_->setText("NPU: N/A");
#endif
}

/* ================================================================
   检测启停 (保持向后兼容, 增加演示/故障感知)
   ================================================================ */
void Widget::startDetection() {
    QString model_path = ConfigManager::instance()
        .getValue("Model/Path", DEFAULT_MODEL_PATH).toString();  // [Fix I-04] 统一默认路径宏

    camera_thread_ = new CameraThread(this);
    preprocess_thread_ = new PreprocessThread(this);
    detection_thread_ = new DetectionThread(model_path, this);
    postprocess_thread_ = new PostprocessThread(this);

    buffer_cap_to_pre_.clear();
    buffer_pre_to_infer_.clear();
    buffer_infer_to_post_.clear();

    camera_thread_->setOutputBuffer(&buffer_cap_to_pre_);
    preprocess_thread_->setInputBuffer(&buffer_cap_to_pre_);
    preprocess_thread_->setOutputBuffer(&buffer_pre_to_infer_);
    detection_thread_->setInputBuffer(&buffer_pre_to_infer_);
    detection_thread_->setOutputBuffer(&buffer_infer_to_post_);
    postprocess_thread_->setInputBuffer(&buffer_infer_to_post_);

    ROIConfig roi;
    roi.enable = ConfigManager::instance().getValue("ROI/Enable", true).toBool(); /* [Fault1-Fix] 默认开启ROI */
    roi.x = ConfigManager::instance().getValue("ROI/X", 0).toInt();
    roi.y = ConfigManager::instance().getValue("ROI/Y", 0).toInt();
    roi.width = ConfigManager::instance().getValue("ROI/Width", 1280).toInt();
    roi.height = ConfigManager::instance().getValue("ROI/Height", 720).toInt();
    QByteArray roiData = roiConfigToBytes(roi);
    preprocess_thread_->setROIConfig(roiData);
    postprocess_thread_->setROIConfig(roiData);

    int npu_core = ConfigManager::instance().getValue("Model/NpuCoreNum", 3).toInt();
    int skip_frame = ConfigManager::instance().getValue("Model/SkipFrame", 2).toInt();
    detection_thread_->setNpuCoreNum(npu_core);
    detection_thread_->setSkipFrame(skip_frame);

    /* 信号连接 */
    connect(camera_thread_, &CameraThread::cameraStatusChanged,
            this, &Widget::onCameraStatusChanged, Qt::QueuedConnection);
    connect(camera_thread_, &CameraThread::logMessage,
            this, &Widget::onLogReceived, Qt::QueuedConnection);
    connect(camera_thread_, &CameraThread::errorOccurred,
            this, &Widget::onErrorOccurred, Qt::QueuedConnection);

    connect(preprocess_thread_, &PreprocessThread::logMessage,
            this, &Widget::onLogReceived, Qt::QueuedConnection);
    connect(preprocess_thread_, &PreprocessThread::errorOccurred,
            this, &Widget::onErrorOccurred, Qt::QueuedConnection);
    connect(preprocess_thread_, &PreprocessThread::preprocessTimeUpdated,
            this, &Widget::onPreprocessMs, Qt::QueuedConnection);

    connect(detection_thread_, &DetectionThread::modelStatusChanged,
            this, &Widget::onModelStatusChanged, Qt::QueuedConnection);
    connect(detection_thread_, &DetectionThread::logMessage,
            this, &Widget::onLogReceived, Qt::QueuedConnection);
    connect(detection_thread_, &DetectionThread::errorOccurred,
            this, &Widget::onErrorOccurred, Qt::QueuedConnection);
    connect(detection_thread_, &DetectionThread::inferTimeUpdated,
            this, &Widget::onInferMs, Qt::QueuedConnection);

    connect(postprocess_thread_, &PostprocessThread::detectionFinished,
            this, &Widget::onDetectionResult, Qt::QueuedConnection);
    connect(postprocess_thread_, &PostprocessThread::defectCountUpdated,
            this, &Widget::onDefectCountUpdated, Qt::QueuedConnection);
    connect(postprocess_thread_, &PostprocessThread::logMessage,
            this, &Widget::onLogReceived, Qt::QueuedConnection);
    connect(postprocess_thread_, &PostprocessThread::insertRecord,
            this, &Widget::onInsertDefectRecord, Qt::QueuedConnection);
    connect(postprocess_thread_, &PostprocessThread::postprocessTimeUpdated,
            this, &Widget::onPostprocessMs, Qt::QueuedConnection);

    camera_thread_->start();
    preprocess_thread_->start();
    detection_thread_->start();
    postprocess_thread_->start();
    thermal_monitor_->start(3000);
    perf_panel_timer_->start(1000);

    if (state_machine_) state_machine_->start();

    /* 修复P1-5：移除GUI线程的QThread::msleep阻塞，改用QEventLoop+QTimer::singleShot
     *   确保摄像头初始化等待期间界面保持响应，不会出现"无响应"冻结。 */
#ifdef __aarch64__
    {
        int wait_cnt = 0;
        while (!camera_thread_->isInitOk() && wait_cnt < 50) {
            QEventLoop loop;
            QTimer::singleShot(100, &loop, &QEventLoop::quit);
            loop.exec();
            wait_cnt++;
        }
    }
#endif
}

void Widget::stopDetection() {
    // [Fix F-10] 先下发所有线程停止指令（并行），再统一轮询等待，
    //   避免串行 wait(5000) 导致的 UI 最长 20 秒冻结
    thermal_monitor_->stop();
    perf_panel_timer_->stop();
    if (state_machine_) state_machine_->stop();

    // 阶段1: 并行下发停止指令（每个stop()内部设置标志+唤醒阻塞调用）
    if (postprocess_thread_)  { postprocess_thread_->stop(); }
    if (detection_thread_)    { detection_thread_->stop(); }
    if (preprocess_thread_)   { preprocess_thread_->stop(); }
    if (camera_thread_)       { camera_thread_->stop(); }

    // 阶段2: 统一轮询等待，总超时 5 秒，200ms 间隔
    /* 修复P1-5：使用QEventLoop替代QThread::msleep，保持事件循环运行，界面不冻结 */
    const int TOTAL_TIMEOUT_MS = 5000;
    const int TICK_MS = 200;
    for (int elapsed = 0; elapsed < TOTAL_TIMEOUT_MS; elapsed += TICK_MS) {
        {
            QEventLoop loop;
            QTimer::singleShot(TICK_MS, &loop, &QEventLoop::quit);
            loop.exec();
        }
        bool allDone = (!camera_thread_       || camera_thread_->isFinished())
                    && (!preprocess_thread_   || preprocess_thread_->isFinished())
                    && (!detection_thread_    || detection_thread_->isFinished())
                    && (!postprocess_thread_  || postprocess_thread_->isFinished());
        if (allDone) break;
    }

    // 阶段3: 超时未退出的线程强制终止并告警
    // [Fix M-7] 显式断开所有信号槽连接，防止残留信号触发导致crash或重复回调
    /* Audit Fix: [P1-3] forceStop使用二级指针直接置空成员变量。
     *   旧实现 th = nullptr 只修改了局部参数，成员变量(camera_thread_等)保持悬空。
     *   deleteLater()后若startDetection()再次调用，旧线程未删除时新线程覆盖成员指针→use-after-free。
     *   新实现用指针的指针直接置空成员变量，确保stopDetection()后成员指针为nullptr。 */
    /* 代码质量修复：移除terminate()调用(Qt文档明确警告其未定义行为)，
     *   改用quit()+wait(1000)优雅退出。超时未退出则仅告警，接受可控泄漏。 */
    auto forceStop = [this](QThread** ppTh, const char* name) { // Audit Fix: [P1-3] QThread** 二级指针
        QThread* th = *ppTh;
        if (th) {
            th->disconnect(this);
        }
        if (th && th->isRunning()) {
            th->quit();                    /* 代码质量修复：quit()替代terminate() */
            if (!th->wait(1000)) {
                qCritical() << "[停止]" << name << "未在1秒内优雅退出，放弃等待(避免terminate未定义行为)";
            }
        }
        if (th) { th->deleteLater(); *ppTh = nullptr; } // Audit Fix: [P1-3] deleteLater后置空成员指针
    };
    forceStop(reinterpret_cast<QThread**>(&camera_thread_),       "摄像头线程");
    forceStop(reinterpret_cast<QThread**>(&preprocess_thread_),   "预处理线程");
    forceStop(reinterpret_cast<QThread**>(&detection_thread_),    "推理线程");
    forceStop(reinterpret_cast<QThread**>(&postprocess_thread_),  "后处理线程");

    SerialPeripheralCtrl::instance().stopAlarm();
    emit SignalBus::instance().sigAlarmStop();
}

void Widget::onStartBtnClicked() {
    if (is_detecting_) return;
    is_detecting_ = true;
    start_btn_->setEnabled(false);
    stop_btn_->setEnabled(true);
    status_label_->setText("状态：启动中...");
    frame_count_ = 0;
    total_defect_count_ = 0;
    total_detected_count_ = 0;
    good_count_ = 0;
    defect_count_label_->setText("缺陷：0");
    total_count_label_->setText("总数：0");
    yield_label_->setText("良率：--");
    fps_timer_->start(1000);
    perf_history_.clear();
    detection_start_time_ = QTime::currentTime();
    runtime_label_->setText("运行：--");
    onLogReceived("[系统] 开始检测...");
    startDetection();
}

void Widget::onStopBtnClicked() {
    if (!is_detecting_) return;
    is_detecting_ = false;
    fps_timer_->stop();
    demo_timer_->stop();
    demo_checkbox_->setChecked(false);
    stopDetection();
    resetUi();
    onLogReceived("[系统] 检测已停止");
}

/* ================================================================
   FPS + 运行时长
   ================================================================ */
void Widget::updateFps() {
    fps_label_->setText(QString("FPS: %1").arg(frame_count_));
    if (detection_start_time_.isValid()) {
        int secs = detection_start_time_.secsTo(QTime::currentTime());
        int h = secs / 3600, m = (secs % 3600) / 60, s = secs % 60;
        runtime_label_->setText(QString("运行: %1:%2:%3")
            .arg(h, 2, 10, QChar('0')).arg(m, 2, 10, QChar('0')).arg(s, 2, 10, QChar('0')));
    }
    frame_count_ = 0;
}

/* ================================================================
   检测结果处理 (含性能埋点 + 分级告警联动)
   ================================================================ */
void Widget::onDetectionResult(const QImage& frame, const QByteArray& resultsData) {
    // [FaultFix] P0-1: 渲染调用移到空工位门控之后，避免无工件时画框
    last_frame_ = frame;
    frame_count_++;

    QList<DetectionBox> results = bytesToDetectionBoxList(resultsData);

    /* 【竞赛加分1.2】性能埋点: 记录各阶段耗时 */
    PerfTrace trace;
    trace.captureUs   = last_capture_us_;
    trace.preprocessUs = (qint64)(ppBuf_[perfIdx_ % PERF_WINDOW] * 1000);
    trace.inferUs      = (qint64)(inferBuf_[perfIdx_ % PERF_WINDOW] * 1000);
    trace.postprocessUs= (qint64)(postBuf_[perfIdx_ % PERF_WINDOW] * 1000);
    trace.totalUs      = trace.captureUs + trace.preprocessUs + trace.inferUs + trace.postprocessUs;
    trace.timestamp    = QDateTime::currentMSecsSinceEpoch();
    updatePerfPanel(trace);

    PerformanceStats stats;
    stats.infer_fps = frame_count_;
    stats.current_mode = current_mode_;
    monitor_page_->updateStats(perfStatsToBytes(stats));

    // [FaultFix] P0-1 + P0-2: 空工位门控前置到渲染之前
    //   P0-1: 仅有效工件时才调用 setFrameAndResults 传入检测框数据
    //   P0-2: 移除置信度二次判定(frameMaxConf < 0.55)，原阈值高于YOLO分类别阈值
    //         (scratch=0.50/chip=0.45/stain=0.40)，会拦截合法缺陷导致舵机无动作
    if (results.isEmpty()) {
        video_widget_->setFrameAndResults(frame, QByteArray());  // 空结果：仅渲染画面，无检测框
        static int s_emptyCnt = 0;
        if (++s_emptyCnt % 30 == 0) {
            qDebug() << "[空工位] 无检测结果, 跳过告警与剔除 (累计:" << s_emptyCnt << "帧)";
        }
        return;  /* 空工位: 不触发告警/剔除/计数 */
    }

    // [FaultFix] P0-1: 仅有效工件时才渲染检测框（原在函数入口无条件渲染）
    video_widget_->setFrameAndResults(frame, resultsData);

    /* 确定最高缺陷等级 */
    DefectLevel max_level = DefectLevel::LIGHT;
    for (const auto& box : results) {
        if (box.level > max_level) max_level = box.level;
    }
    // [FaultFix-P0-3a] 状态机加固: 非空检测结果最低触发L1剔除
    //   原逻辑: max_level==LIGHT → levelInt=0 → doReject(0) → 仅绿灯, 无舵机动作
    //   新逻辑: results非空时最低levelInt=1, 确保"检出即剔除", 杜绝检出但不动作
    //   配合P0-2(NORMAL阈降至0.35): 极小面积噪声(area<900)仍可能为LIGHT, 此处作为防御纵深
    int levelInt = (max_level == DefectLevel::SERIOUS) ? 2
                 : (results.size() > 0) ? 1 : 0;

    // [Fix] 自由运行模式下，将检测结果回传给状态机驱动总数统计
    // [Fault2-Fix] 缩减节流至1秒(原3秒), 且工件到位后500ms内首次检测立即触发(不节流)
    if (state_machine_ && state_machine_->currentState() == WpState::IDLE) {
        static qint64 s_lastInferenceDoneMs = 0;
        qint64 now = QDateTime::currentMSecsSinceEpoch();
        qint64 minInterval = 1000;  // [Fault2-Fix] 降至1秒节流(原3秒)

        // [Fault2-Fix] 工件到位免节流：工件存在且500ms内收到triggerCapture时立即触发
        //   m_workpiecePresent: STM32工件到位时为true, 无工件时为false(自由运行常开=true)
        //   m_pendingTriggerCapture: triggerCapture信号置位→下一个检测结果立即通知状态机
        bool bypassThrottle = false;
        if (m_workpiecePresent && m_lastTriggerCaptureMs > 0
            && (now - m_lastTriggerCaptureMs) < 500) {
            bypassThrottle = true;
            minInterval = 0;
        }
        if (m_pendingTriggerCapture) {
            bypassThrottle = true;
            minInterval = 0;
            m_pendingTriggerCapture = false;
        }

        if (now - s_lastInferenceDoneMs > minInterval) {
            s_lastInferenceDoneMs = now;
            state_machine_->onInferenceDone(levelInt);
        } else {
            // [Fault2-Fix] 节流触发时输出WARN日志，说明当前处于节流期
            static qint64 s_lastThrottleLogMs = 0;
            if (now - s_lastThrottleLogMs > 2000) {  // 每2秒最多输出一次，避免刷屏
                s_lastThrottleLogMs = now;
                qDebug() << "[WARN][节流] 当前处于节流期(间隔<" << minInterval
                         << "ms), 剔除指令暂不执行 | "
                         << "距上次:" << (now - s_lastInferenceDoneMs) << "ms"
                         << "| 工件到位:" << (m_workpiecePresent ? "是" : "否")
                         << "| bypass:" << (bypassThrottle ? "是" : "否");
            }
        }
    }

    if (results.size() > 0) {
        status_label_->setText(QString("状态：检测到缺陷(L%1)").arg(levelInt));
    } else {
        status_label_->setText("状态：正常运行");
    }

    /* [Fix B1] 计数统一: WorkpieceStateMachine仅由STM32工件到位信号驱动,
     *  onDetectionResult不再触发状态机计数, 消除双重计数机制。
     *  缺陷计数→DefectTracker(postprocess_thread发射defectCountUpdated)
     *  工件计数→WorkpieceStateMachine(statsUpdated信号)
     *  两者语义不同, 各司其职, UI层分别展示 */

    /* 【修复】告警节流: 每2秒最多触发一次声光告警, 避免蜂鸣器+串口日志刷屏 */
    static qint64 s_lastAlarmMs = 0;
    auto& sp = SerialPeripheralCtrl::instance();
    if (sp.isInited() && results.size() > 0) {
        qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (now - s_lastAlarmMs > 2000) {
            s_lastAlarmMs = now;
            if (max_level == DefectLevel::SERIOUS) {
                sp.triggerBuzzerPattern(2);
            } else if (max_level == DefectLevel::NORMAL) {
                sp.triggerBuzzerPattern(1);
            }
        }
    }
}

/* ================================================================
   状态回调 (保持向后兼容)
   ================================================================ */
void Widget::onCameraStatusChanged(bool connected, const QString& msg) {
    if (connected) {
        camera_status_label_->setText("CAM: OK");
        camera_status_label_->setStyleSheet("color: #2E8B57; font-weight: bold;");
    } else {
        camera_status_label_->setText("CAM: OFF");
        camera_status_label_->setStyleSheet("color: #DC143C; font-weight: bold;");
    }
    onLogReceived("[摄像头] " + msg);
}

void Widget::onModelStatusChanged(bool loaded, const QString& msg) {
    if (loaded) {
        status_label_->setText("状态：运行中");
        status_led_->setStyleSheet(
            "background-color:#2E8B57; border-radius:8px; border:1px solid #228B22;");
    }
    onLogReceived("[模型] " + msg);
}

void Widget::onErrorOccurred(const QString& errorMsg) {
    QMessageBox::critical(this, "系统错误", errorMsg);
    onLogReceived("[错误] " + errorMsg);
    onStopBtnClicked();
}

void Widget::onLogReceived(const QString& msg) {
    QString time = QDateTime::currentDateTime().toString("HH:mm:ss.zzz");
    log_edit_->append(QString("[%1] %2").arg(time).arg(msg));
}

void Widget::onTemperatureUpdated(float cpuTemp, float npuTemp) {
    monitor_page_->updateTemperature(cpuTemp, npuTemp);
}

void Widget::onScheduleModeChanged(ScheduleMode mode) {
    current_mode_ = mode;
    QString mode_str;
    switch (mode) {
        case ScheduleMode::PERFORMANCE: mode_str = "性能模式"; break;
        case ScheduleMode::BALANCED: mode_str = "平衡模式"; break;
        case ScheduleMode::POWERSAVE: mode_str = "省电模式"; break;
    }
    onLogReceived("[系统] 切换至" + mode_str);
    if (detection_thread_) {
        int skip = 1;
        switch (mode) {
            case ScheduleMode::PERFORMANCE: skip = 1; break;
            case ScheduleMode::BALANCED: skip = 2; break;
            case ScheduleMode::POWERSAVE: skip = 3; break;
        }
        detection_thread_->setSkipFrame(skip);
    }
}

void Widget::onDefectCountUpdated(int totalCount) {
    total_defect_count_ = totalCount;
    defect_count_label_->setText(QString("缺陷: %1").arg(total_defect_count_));
}

void Widget::onAlarmTriggered(DefectLevel level) {
    status_led_->setStyleSheet(
        "background-color:#DC143C; border-radius:8px; border:1px solid #8B0000;");
    if (level == DefectLevel::SERIOUS) {
        alert_banner_->setText(QString("[严重告警] 检测到严重缺陷! 累计缺陷: %1")
            .arg(total_defect_count_));
        alert_banner_->setVisible(true);
        alert_timer_->start(3000);
    }
    // 声光告警
    SerialPeripheralCtrl::instance().triggerAlarm(level);

    // [Fault2-Fix] 防御纵深：告警触发时同步下发舵机剔除指令
    //   状态机路径(onInferenceDone→doReject)为主路径，此处为备份路径，
    //   确保即使状态机卡在异常状态，舵机仍能执行剔除动作。
    {
        auto& sp = SerialPeripheralCtrl::instance();

        // [P0-Fault2-Fix] 前置检查：确认串口外设控制器已初始化且STM32在线
        if (!sp.isInited()) {
            static int s_spNotInitCnt = 0;
            if (++s_spNotInitCnt % 10 == 0) {
                qWarning() << "[WARN][剔除] SerialPeripheralCtrl未初始化, "
                           << "舵机剔除不可用 (累计" << s_spNotInitCnt << "次)";
            }
            return;  // 注意：onAlarmTriggered无后续代码，此处return安全
        }
        if (!sp.isStmOnline()) {
            static int s_stmOfflineCnt = 0;
            if (++s_stmOfflineCnt % 10 == 0) {
                qWarning() << "[WARN][剔除] STM32离线, 跳过舵机剔除 "
                           << "(累计" << s_stmOfflineCnt << "次)";
            }
            return;
        }

        int rejectLevel = (level == DefectLevel::SERIOUS) ? 2
                       : (level == DefectLevel::NORMAL)  ? 1 : 0;
        if (rejectLevel > 0) {
            // [R2-Mitigation] 舵机冷却期互斥：告警直接路径与状态机路径共用同一时间戳
            qint64 now = QDateTime::currentMSecsSinceEpoch();
            if (now - m_lastRejectMs < REJECT_COOLDOWN_MS) {
                static int s_cooldownSkip = 0;
                if (++s_cooldownSkip % 10 == 0) {
                    qDebug() << "[R2] 冷却期跳过告警直接触发 L" << rejectLevel
                             << "(累计跳过:" << s_cooldownSkip << "次)";
                }
                return;  // 冷却期内，跳过（无后续代码，return安全）
            }
            m_lastRejectMs = now;

            // [P0-Fault2-Fix] 记录剔除指令生成时刻与参数
            qint64 cmdTs = now;
            onLogReceived(QString("[剔除] 告警直接触发 → 生成舵机剔除指令 L%1 | "
                                  "缺陷等级=%2 | 时间戳=%3")
                .arg(rejectLevel)
                .arg(level == DefectLevel::SERIOUS ? "SERIOUS" :
                     level == DefectLevel::NORMAL  ? "NORMAL"  : "LIGHT")
                .arg(cmdTs));

            sp.rejectByLevel(rejectLevel);

            // [P0-Fault2-Fix] 记录指令发送完成状态
            onLogReceived(QString("[剔除] 舵机L%1指令已通过串口下发 | "
                                  "STM32在线=%2 | 累计告警=%3")
                .arg(rejectLevel)
                .arg(sp.isStmOnline() ? "是" : "否")
                .arg(total_defect_count_));

            // 周期性统计日志（每10次输出汇总，避免刷屏）
            static int s_directRejectCnt = 0;
            if (++s_directRejectCnt % 10 == 0) {
                qDebug() << "[剔除] 舵机直接触发统计: L" << rejectLevel
                         << "| 累计直接触发:" << s_directRejectCnt << "次"
                         << "| 累计缺陷总数:" << total_defect_count_;
            }
        } else {
            // rejectLevel == 0 (LIGHT级别缺陷，不需要剔除)
            static int s_skipRejectCnt = 0;
            if (++s_skipRejectCnt % 30 == 0) {
                qDebug() << "[剔除] LIGHT级别缺陷, 跳过舵机剔除 (累计:" << s_skipRejectCnt << "次)";
            }
        }
    }
}

void Widget::onStatsUpdated(int total, int good, float rate) {
    Q_UNUSED(good)
    total_count_label_->setText(QString("总数: %1").arg(total));
    yield_label_->setText(QString("良率: %1%").arg(rate, 0, 'f', 1));
    if (rate >= 95.0f)
        yield_label_->setStyleSheet("font-size: 11px; color: #2E8B57; font-weight: bold;");
    else if (rate >= 80.0f)
        yield_label_->setStyleSheet("font-size: 11px; color: #FF8C00; font-weight: bold;");
    else
        yield_label_->setStyleSheet("font-size: 11px; color: #DC143C; font-weight: bold;");

    // [Fault2-Fix] 状态机完成一轮工件处理后，复位工件到位标志
    //   等待下一个triggerCapture重新置位
    //   修复P1-18：自由运行模式(m_workpiecePresent初始true, 无STM32)不清除标志，
    //   确保持续检测不被中断。仅STM32联动模式下才在每轮处理后复位等待下次工件到位。 */
    if (m_workpiecePresent && state_machine_ && state_machine_->currentState() != WpState::IDLE) {
        // STM32联动模式：状态机处于非IDLE状态说明由工件到位触发，完成后复位
        // 自由运行模式：状态机始终回到IDLE，不会被误清
    }
    if (m_workpiecePresent && SerialPeripheralCtrl::instance().isStmOnline()) {
        m_workpiecePresent = false;
        qDebug() << "[工件] STM32联动模式: 状态机完成处理, workpiecePresent→false (等待下一个工件到位)";
    }
}

/* ================================================================
   滑动平均耗时
   ================================================================ */
void Widget::onPreprocessMs(float ms) {
    ppBuf_[perfIdx_ % PERF_WINDOW] = ms;
    float sum = 0; int n = 0;
    for (int i = 0; i < PERF_WINDOW && ppBuf_[i] > 0; i++) { sum += ppBuf_[i]; n++; }
    if (n > 0) {
        ppMsLabel_->setText(QString("预处理: %1ms").arg(sum/n, 0, 'f', 1));
        ppMsLabel_->setStyleSheet(sum/n > 5.0f
            ? "font-size:11px; color:#FF8C00;" : "font-size:11px; color:#888;");
    }
}
void Widget::onInferMs(float, float infer, float) {
    inferBuf_[perfIdx_ % PERF_WINDOW] = infer;
    float sum = 0; int n = 0;
    for (int i = 0; i < PERF_WINDOW && inferBuf_[i] > 0; i++) { sum += inferBuf_[i]; n++; }
    if (n > 0) {
        inferMsLabel_->setText(QString("推理: %1ms").arg(sum/n, 0, 'f', 1));
        inferMsLabel_->setStyleSheet(sum/n > 35.0f
            ? "font-size:11px; color:#FF8C00;" : "font-size:11px; color:#888;");
    }
}
void Widget::onPostprocessMs(float ms) {
    postBuf_[perfIdx_ % PERF_WINDOW] = ms;
    float sum = 0; int n = 0;
    for (int i = 0; i < PERF_WINDOW && postBuf_[i] > 0; i++) { sum += postBuf_[i]; n++; }
    perfIdx_++;
    if (n > 0) {
        postMsLabel_->setText(QString("后处理: %1ms").arg(sum/n, 0, 'f', 1));
        postMsLabel_->setStyleSheet(sum/n > 3.0f
            ? "font-size:11px; color:#FF8C00;" : "font-size:11px; color:#888;");
    }
}

void Widget::onInsertDefectRecord(const QByteArray& recordData, const QString& imagePath) {
    DefectRecord record = bytesToDefectRecord(recordData);
    // [Fix B3] 改为成员变量, 检测停止时在 resetUi 中清零, 避免重启后trackID冲突
    if (saved_track_ids_.contains(record.track_id)) return;
    saved_track_ids_.insert(record.track_id);
    if (++insert_count_ > 1000 && saved_track_ids_.size() > 2000) {
        saved_track_ids_.clear(); insert_count_ = 0;
    }
    bool ok = DBManager::instance().insertDefectRecord(record, imagePath);
    if (ok) {
        qDebug() << "[DB] 缺陷记录已写入, track_id:" << record.track_id;
    } else {
        qWarning() << "[DB] 缺陷记录写入失败, track_id:" << record.track_id;
    }
}

void Widget::resetUi() {
    start_btn_->setEnabled(true);
    stop_btn_->setEnabled(false);
    status_label_->setText("状态：已停止");
    status_led_->setStyleSheet("background-color:#999; border-radius:8px; border:1px solid #666;");
    alert_banner_->setVisible(false);
    fps_label_->setText("FPS: 0");
    defect_count_label_->setText("缺陷: 0");
    total_count_label_->setText("总数: 0");
    yield_label_->setText("良率: --");
    saved_track_ids_.clear(); insert_count_ = 0;  // [Fix B3] 重启时清空trackID去重集合
    avg_latency_label_->setText("耗时: --ms");
    npu_usage_label_->setText("NPU: --%");
    throughput_label_->setText("节拍: --");
    fault_status_label_->setText("");
    camera_status_label_->setText("CAM: --");
    camera_status_label_->setStyleSheet("color: #666;");
    video_widget_->clearFrame();
    last_frame_ = QImage();
    current_mode_ = ScheduleMode::PERFORMANCE;
}
