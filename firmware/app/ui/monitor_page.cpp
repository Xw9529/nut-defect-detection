// 监控页实时数据可视化 — 自绘趋势折线图 + 缺陷统计面板
#include "monitor_page.h"
#include "common/data_structs.h"
#include "common/serialization_utils.h"
#include <QFont>
#include <QPainter>
#include <QPen>
#include <QtMath>

// ========== TrendChart: QPainter自绘实时折线图 ==========
TrendChart::TrendChart(QWidget *parent) : QWidget(parent) {
    setMinimumHeight(100);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

void TrendChart::setTitle(const QString& title)    { m_title = title; update(); }
void TrendChart::setYLabel(const QString& label)   { m_yLabel = label; update(); }
void TrendChart::setLineColor(const QColor& color) { m_lineColor = color; update(); }
void TrendChart::clearData() { m_data.clear(); m_minVal = 0; m_maxVal = 100; update(); }

void TrendChart::appendData(float value) {
    m_data.append(value);
    if (m_data.size() > MAX_POINTS) m_data.pop_front();
    autoScale();
    update();
}

void TrendChart::autoScale() {
    if (m_data.isEmpty()) { m_minVal = 0; m_maxVal = 100; return; }
    m_minVal = m_data[0]; m_maxVal = m_data[0];
    for (float v : m_data) {
        if (v < m_minVal) m_minVal = v;
        if (v > m_maxVal) m_maxVal = v;
    }
    float range = m_maxVal - m_minVal;
    if (range < 1.0f) { m_maxVal = m_minVal + 10.0f; range = 10.0f; }
    m_minVal -= range * 0.1f; if (m_minVal < 0) m_minVal = 0;
    m_maxVal += range * 0.1f;
}

void TrendChart::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    int w = width(), h = height();
    int margin_left = 45, margin_right = 10, margin_top = 20, margin_bottom = 25;
    int plotW = w - margin_left - margin_right;
    int plotH = h - margin_top - margin_bottom;

    // 背景 + 网格
    p.fillRect(rect(), QColor(245, 245, 250));
    p.setPen(QPen(QColor(220, 220, 230), 1));
    for (int i = 0; i <= 4; i++) {
        int y = margin_top + plotH * i / 4;
        p.drawLine(margin_left, y, w - margin_right, y);
    }
    for (int i = 0; i <= 6; i++) {
        int x = margin_left + plotW * i / 6;
        p.drawLine(x, margin_top, x, h - margin_bottom);
    }

    // 坐标轴
    p.setPen(QPen(QColor(100, 100, 100), 2));
    p.drawLine(margin_left, margin_top, margin_left, h - margin_bottom);
    p.drawLine(margin_left, h - margin_bottom, w - margin_right, h - margin_bottom);

    // Y轴刻度
    p.setPen(QColor(120, 120, 120));
    p.setFont(QFont("Monospace", 6));
    for (int i = 0; i <= 4; i++) {
        float val = m_maxVal - (m_maxVal - m_minVal) * i / 4.0f;
        p.drawText(2, margin_top + plotH * i / 4 + 4, QString::number(val, 'f', 1));
    }

    // X轴时间标签（最近N秒）
    int n = m_data.size();
    for (int i = 0; i <= 5; i++) {
        int sec = qMax(0, n - (6 - i) * qMax(1, n / 6));
        p.drawText(margin_left + plotW * i / 6 - 12, h - 3, QString("-%1s").arg(n - sec));
    }

    // 标题
    p.setPen(QColor(60, 60, 60));
    p.setFont(QFont("Microsoft YaHei", 8, QFont::Bold));
    p.drawText(margin_left, 16, m_title);

    // 数据曲线
    if (m_data.size() < 2) return;
    float range = m_maxVal - m_minVal;
    if (range < 0.01f) range = 1.0f;
    QPen linePen(m_lineColor, 2);
    p.setPen(linePen);
    QPointF prev;
    for (int i = 0; i < m_data.size(); i++) {
        float x = margin_left + (float)i / (MAX_POINTS - 1) * plotW;
        float y = margin_top + (1.0f - (m_data[i] - m_minVal) / range) * plotH;
        if (i > 0) p.drawLine(prev, QPointF(x, y));
        prev = QPointF(x, y);
    }
    // 末端数据值标注
    if (!m_data.isEmpty()) {
        p.setPen(m_lineColor);
        p.setFont(QFont("Monospace", 7, QFont::Bold));
        p.drawText(w - margin_right - 50, margin_top + 5,
                   QString::number(m_data.last(), 'f', 1) + " " + m_yLabel);
    }
}

// ========== MonitorPage: 主监控页 ==========
MonitorPage::MonitorPage(QWidget *parent) : QWidget(parent) { setupUi(); }

void MonitorPage::setupUi() {
    QVBoxLayout* main_layout = new QVBoxLayout(this);
    main_layout->setSpacing(5);
    main_layout->setContentsMargins(8, 6, 8, 6);

    // 标题
    QLabel* title = new QLabel("系统性能监控");
    title->setStyleSheet("font-size: 15px; font-weight: bold; color: #333;");
    main_layout->addWidget(title);

    // ===== 趋势图区（3列） =====
    QHBoxLayout* chart_row = new QHBoxLayout();
    fps_chart_ = new TrendChart();
    fps_chart_->setTitle("推理FPS");
    fps_chart_->setYLabel("FPS");
    fps_chart_->setLineColor(QColor(46, 139, 87));
    chart_row->addWidget(fps_chart_);

    temp_chart_ = new TrendChart();
    temp_chart_->setTitle("温度曲线");
    temp_chart_->setYLabel("°C");
    temp_chart_->setLineColor(QColor(220, 20, 60));
    chart_row->addWidget(temp_chart_);

    latency_chart_ = new TrendChart();
    latency_chart_->setTitle("端到端延迟");
    latency_chart_->setYLabel("ms");
    latency_chart_->setLineColor(QColor(65, 105, 225));
    chart_row->addWidget(latency_chart_);

    /* 竞赛优化：缺陷累计趋势图 */
    defect_chart_ = new TrendChart();
    defect_chart_->setTitle("缺陷检出趋势");
    defect_chart_->setYLabel("个");
    defect_chart_->setLineColor(QColor(255, 140, 0));
    chart_row->addWidget(defect_chart_);
    main_layout->addLayout(chart_row);

    /* 国赛亮点：自适应阈值动态曲线（第二行） */
    QHBoxLayout* chart_row2 = new QHBoxLayout();
    thr_chart_ = new TrendChart();
    thr_chart_->setTitle("自适应光照阈值");
    thr_chart_->setYLabel("阈值");
    thr_chart_->setLineColor(QColor(178, 34, 34));
    chart_row2->addWidget(thr_chart_);
    main_layout->addLayout(chart_row2);

    // ===== 数字面板区 =====
    QHBoxLayout* card_layout = new QHBoxLayout();
    card_layout->setSpacing(6);
    auto makeCard = [](const QString& title, QLabel*& label, const QString& color, const QString& init) -> QGroupBox* {
        QGroupBox* box = new QGroupBox(title);
        box->setStyleSheet("QGroupBox{font-weight:bold;padding:6px;border:1px solid #ddd;border-radius:4px;}");
        QVBoxLayout* lay = new QVBoxLayout(box);
        label = new QLabel(init);
        label->setStyleSheet(QString("font-size:15px;font-weight:bold;color:%1;").arg(color));
        label->setAlignment(Qt::AlignCenter);
        lay->addWidget(label);
        return box;
    };
    card_layout->addWidget(makeCard("FPS",      fps_label_,            "#2E8B57", "0 FPS"));
    card_layout->addWidget(makeCard("CPU温度",  cpu_temp_label_,       "#FF8C00", "-- ℃"));
    card_layout->addWidget(makeCard("NPU温度",  npu_temp_label_,       "#DC143C", "-- ℃"));
    card_layout->addWidget(makeCard("推理成功率", success_rate_label_, "#4169E1", "-- %"));
    /* 竞赛优化：CPU/NPU占用率实时显示 */
    card_layout->addWidget(makeCard("CPU使用率", cpu_usage_label_,     "#6A5ACD", "-- %"));
    card_layout->addWidget(makeCard("NPU使用率", npu_usage_label_,     "#20B2AA", "-- %"));
    /* 国赛冲刺：自适应阈值 + 运行时长 + 累计处理数 */
    card_layout->addWidget(makeCard("有效阈值", adaptive_thr_label_,   "#DC143C", "--"));
    card_layout->addWidget(makeCard("运行时长", runtime_label_,        "#333333", "0s"));
    card_layout->addWidget(makeCard("累计处理", processed_label_,      "#2E8B57", "0件"));
    main_layout->addLayout(card_layout);

    // 耗时行
    QGroupBox* latency_box = new QGroupBox("推理各阶段耗时");
    latency_box->setStyleSheet("QGroupBox{font-weight:bold;padding:6px;border:1px solid #ddd;border-radius:4px;}");
    QHBoxLayout* lat_row = new QHBoxLayout(latency_box);
    preprocess_ms_label_ = new QLabel("预处理：-- ms");  preprocess_ms_label_->setStyleSheet("font-size:11px;");
    infer_ms_label_      = new QLabel("NPU推理：-- ms"); infer_ms_label_->setStyleSheet("font-size:11px;font-weight:bold;color:#DC143C;");
    postprocess_ms_label_= new QLabel("后处理：-- ms");  postprocess_ms_label_->setStyleSheet("font-size:11px;");
    total_latency_label_ = new QLabel("总延迟：-- ms");  total_latency_label_->setStyleSheet("font-size:11px;font-weight:bold;color:#2E8B57;");
    schedule_mode_label_ = new QLabel("性能模式");       schedule_mode_label_->setStyleSheet("font-size:11px;color:#4169E1;");
    lat_row->addWidget(preprocess_ms_label_);
    lat_row->addWidget(infer_ms_label_);
    lat_row->addWidget(postprocess_ms_label_);
    lat_row->addWidget(total_latency_label_);
    lat_row->addWidget(schedule_mode_label_);
    main_layout->addWidget(latency_box);

    // ===== 缺陷统计面板 =====
    QGroupBox* defect_box = new QGroupBox("今日缺陷统计");
    defect_box->setStyleSheet("QGroupBox{font-weight:bold;padding:6px;border:1px solid #ddd;border-radius:4px;}");
    QHBoxLayout* defect_row = new QHBoxLayout(defect_box);
    auto makeDefectLabel = [](const QString& text, const QString& color) -> QLabel* {
        QLabel* lb = new QLabel(text);
        lb->setStyleSheet(QString("font-size:13px;font-weight:bold;color:%1;padding:3px 8px;").arg(color));
        lb->setAlignment(Qt::AlignCenter);
        return lb;
    };
    defect_total_label_   = makeDefectLabel("总数: 0",   "#333");
    defect_serious_label_ = makeDefectLabel("严重: 0",   "#DC143C");
    defect_normal_label_  = makeDefectLabel("一般: 0",   "#FF8C00");
    defect_light_label_   = makeDefectLabel("轻微: 0",   "#808080");
    defect_row->addWidget(defect_total_label_);
    defect_row->addWidget(defect_serious_label_);
    defect_row->addWidget(defect_normal_label_);
    defect_row->addWidget(defect_light_label_);
    defect_row->addStretch();
    main_layout->addWidget(defect_box);
    main_layout->addStretch();
}

void MonitorPage::updateStats(const QByteArray& statsData) {
    // 反序列化性能统计数据
    PerformanceStats stats = bytesToPerfStats(statsData);

    fps_label_->setText(QString("%1 FPS").arg(stats.infer_fps, 0, 'f', 1));
    preprocess_ms_label_->setText(QString("预处理：%1 ms").arg(stats.preprocess_ms, 0, 'f', 2));
    infer_ms_label_->setText(QString("NPU推理：%1 ms").arg(stats.infer_ms, 0, 'f', 2));
    postprocess_ms_label_->setText(QString("后处理：%1 ms").arg(stats.postprocess_ms, 0, 'f', 2));
    total_latency_label_->setText(QString("总延迟：%1 ms").arg(stats.total_latency_ms, 0, 'f', 2));
    success_rate_label_->setText(QString("%1 %").arg(stats.success_rate, 0, 'f', 1));

    QString mode_str;
    switch (stats.current_mode) {
        case ScheduleMode::PERFORMANCE: mode_str = "性能模式"; break;
        case ScheduleMode::BALANCED:    mode_str = "平衡模式"; break;
        case ScheduleMode::POWERSAVE:   mode_str = "省电模式"; break;
    }
    schedule_mode_label_->setText(mode_str);

    // 更新缺陷统计 — 竞赛优化：修复normal/light标签永不更新，绑定真实数据
    defect_total_label_->setText(QString("总数: %1").arg(stats.defect_count_today));
    defect_serious_label_->setText(QString("严重: %1").arg(stats.alarm_count));
    defect_normal_label_->setText(QString("一般: %1").arg(stats.normal_count));
    defect_light_label_->setText(QString("轻微: %1").arg(stats.light_count));

    // 竞赛优化：CPU/NPU使用率
    cpu_usage_label_->setText(QString("%1 %").arg(stats.cpu_usage, 0, 'f', 1));
    npu_usage_label_->setText(QString("%1 %").arg(stats.npu_usage, 0, 'f', 1));

    /* 国赛冲刺：自适应阈值、运行时长、累计处理数 */
    /* 国赛优化：显示基础阈值+偏置+实际生效阈值，与检测门控使用完全一致的值 */
    adaptive_thr_label_->setText(QString("基础%1+偏置%2=%3")
        .arg(stats.base_threshold, 0, 'f', 2)
        .arg(stats.applied_bias, 0, 'f', 3)
        .arg(stats.adaptive_threshold, 0, 'f', 3));
    thr_chart_->appendData(stats.adaptive_threshold * 100.0f);  /* 国赛亮点：阈值×100方便观察 */
    int hrs = stats.runtime_seconds / 3600;
    int min = (stats.runtime_seconds % 3600) / 60;
    runtime_label_->setText(QString("%1h%2m").arg(hrs).arg(min, 2, 10, QChar('0')));
    processed_label_->setText(QString("%1件").arg(stats.total_processed));

    // 更新趋势图
    fps_chart_->appendData(stats.infer_fps);
    latency_chart_->appendData(stats.total_latency_ms);
    defect_chart_->appendData(static_cast<float>(stats.defect_count_today));  /* 竞赛优化：缺陷累计趋势 */

    // 历史缓存
    fps_history_.append(stats.infer_fps);
    if (fps_history_.size() > MAX_HISTORY) fps_history_.pop_front();
    defect_history_.append(stats.defect_count_today);
    if (defect_history_.size() > MAX_HISTORY) defect_history_.pop_front();
}

void MonitorPage::updateTemperature(float cpuTemp, float npuTemp) {
    cpu_temp_label_->setText(QString("%1 ℃").arg(cpuTemp, 0, 'f', 1));
    npu_temp_label_->setText(QString("%1 ℃").arg(npuTemp, 0, 'f', 1));
    float maxTemp = qMax(cpuTemp, npuTemp);
    temp_chart_->appendData(maxTemp > 0 ? maxTemp : 0);
    temp_history_.append(maxTemp);
    if (temp_history_.size() > MAX_HISTORY) temp_history_.pop_front();
}
