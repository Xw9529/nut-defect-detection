#ifndef HISTORY_PAGE_H
#define HISTORY_PAGE_H

// 【优化P2-5】历史记录页统计分析 — 新增饼图+柱状图 + 缺陷统计子Tab
#include <QWidget>
#include <QTableWidget>
#include <QPushButton>
#include <QLineEdit>
#include <QComboBox>
#include <QDateEdit>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QLabel>
#include <QGroupBox>
#include <QTabWidget>

// 自绘饼图控件
class PieChart : public QWidget {
    Q_OBJECT
public:
    explicit PieChart(QWidget *parent = nullptr);
    void setData(const QVector<QPair<QString, float>>& slices, const QVector<QColor>& colors);
protected:
    void paintEvent(QPaintEvent *event) override;
private:
    QVector<QPair<QString, float>> m_slices;
    QVector<QColor> m_colors;
};

// 自绘柱状图控件
class BarChart : public QWidget {
    Q_OBJECT
public:
    explicit BarChart(QWidget *parent = nullptr);
    void setData(const QVector<QPair<QString, int>>& bars, const QColor& color);
protected:
    void paintEvent(QPaintEvent *event) override;
private:
    QVector<QPair<QString, int>> m_bars;
    QColor m_color = QColor(65, 105, 225);
};

class HistoryPage : public QWidget {
    Q_OBJECT
public:
    explicit HistoryPage(QWidget *parent = nullptr);

public slots:
    void refreshTable();
    void refreshStats();

private slots:
    void onQueryClicked();
    void onExportClicked();
    void onClearClicked();

private:
    void setupUi();
    void initTable();

    QTabWidget*  tab_widget_;
    QTableWidget* table_;
    QLineEdit*    classFilter_;
    QComboBox*    levelFilter_;
    QDateEdit*    startDate_;
    QDateEdit*    endDate_;
    QPushButton*  queryBtn_;
    QPushButton*  exportBtn_;
    QPushButton*  clearBtn_;

    // 统计分析控件
    PieChart* pie_chart_;
    BarChart* bar_chart_;
    QLabel*  stats_summary_;
};

#endif // HISTORY_PAGE_H
