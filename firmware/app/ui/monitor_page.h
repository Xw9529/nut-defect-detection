#ifndef MONITOR_PAGE_H
#define MONITOR_PAGE_H

// 监控页实时数据可视化 — 自绘趋势折线图 + 缺陷统计面板
#include <QWidget>
#include <QLabel>
#include <QTimer>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGroupBox>
#include <QTabWidget>
#include <QByteArray>
#include <QVector>
#include <QColor>

// 前向声明（完整定义在 data_structs.h，仅供 .cpp 使用）
struct PerformanceStats;

// 自绘折线图控件
class TrendChart : public QWidget {
    Q_OBJECT
public:
    explicit TrendChart(QWidget *parent = nullptr);
    void setTitle(const QString& title);
    void setYLabel(const QString& label);
    void setLineColor(const QColor& color);
    void appendData(float value);
    void clearData();
protected:
    void paintEvent(QPaintEvent *event) override;
private:
    QString m_title;
    QString m_yLabel;
    QColor  m_lineColor = QColor(46, 139, 87);
    QVector<float> m_data;
    static const int MAX_POINTS = 60;  // 最近60秒
    float m_minVal = 0, m_maxVal = 100;
    void autoScale();
};

class MonitorPage : public QWidget {
    Q_OBJECT
public:
    explicit MonitorPage(QWidget *parent = nullptr);

public slots:
    // 接收序列化的性能统计数据（由信号槽传递字节流）
    void updateStats(const QByteArray& statsData);
    void updateTemperature(float cpuTemp, float npuTemp);

private:
    void setupUi();

    // 折线图控件
    TrendChart* fps_chart_;
    TrendChart* temp_chart_;
    TrendChart* latency_chart_;
    TrendChart* defect_chart_;   /* 竞赛优化：缺陷趋势折线图 */
    TrendChart* thr_chart_;      /* 国赛亮点：自适应阈值动态曲线 */

    // 数字标签
    QLabel* fps_label_;
    QLabel* cpu_temp_label_;
    QLabel* npu_temp_label_;
    QLabel* preprocess_ms_label_;
    QLabel* infer_ms_label_;
    QLabel* postprocess_ms_label_;
    QLabel* total_latency_label_;
    QLabel* schedule_mode_label_;
    QLabel* success_rate_label_;
    QLabel* cpu_usage_label_;    /* 竞赛优化：CPU占用率 */
    QLabel* npu_usage_label_;    /* 竞赛优化：NPU占用率 */
    QLabel* adaptive_thr_label_; /* 国赛冲刺：自适应光照有效阈值 */
    QLabel* runtime_label_;      /* 国赛冲刺：运行时长 */
    QLabel* processed_label_;    /* 国赛冲刺：累计处理工件数 */

    // 缺陷统计面板
    QLabel* defect_total_label_;
    QLabel* defect_serious_label_;
    QLabel* defect_normal_label_;
    QLabel* defect_light_label_;

    QVector<float> fps_history_;
    QVector<float> temp_history_;
    QVector<int>   defect_history_;  /* 竞赛优化：缺陷累计趋势 */
    static const int MAX_HISTORY = 60;
};

#endif // MONITOR_PAGE_H
