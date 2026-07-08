// 【优化P2-5】历史记录页统计分析 — 缺陷分布饼图 + 7天趋势柱状图
#include "history_page.h"
#include "utils/db_manager.h"
#include <QCoreApplication>
#include <QHeaderView>
#include <QMessageBox>
#include <QFileDialog>
#include <QFile>
#include <QTextStream>
#include <QDateTime>
#include <QSqlQuery>
#include <QSqlRecord>
#include <QSqlError>
#include <QPainter>
#include <QtMath>

// ========== PieChart: QPainter自绘饼图 ==========
PieChart::PieChart(QWidget *parent) : QWidget(parent) {
    setMinimumSize(160, 150);
}
void PieChart::setData(const QVector<QPair<QString, float>>& slices, const QVector<QColor>& colors) {
    m_slices = slices; m_colors = colors; update();
}
void PieChart::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    if (m_slices.isEmpty()) {
        p.setPen(Qt::gray);
        p.drawText(rect(), Qt::AlignCenter, "暂无数据");
        return;
    }
    float total = 0;
    for (auto& s : m_slices) total += s.second;
    if (total <= 0) { p.drawText(rect(), Qt::AlignCenter, "暂无数据"); return; }

    int r = qMin(width(), height()) / 2 - 30;
    QPoint center(width() / 2, height() / 2);
    float startAngle = 90.0f * 16;
    for (int i = 0; i < m_slices.size(); i++) {
        float span = m_slices[i].second / total * 360.0f * 16;
        QColor c = i < m_colors.size() ? m_colors[i] : QColor(128, 128, 128);
        p.setBrush(c);
        p.setPen(Qt::white);
        p.drawPie(QRect(center.x() - r, center.y() - r, r * 2, r * 2), (int)startAngle, (int)span);
        startAngle += span;
    }
    // 图例
    int ly = 10;
    p.setFont(QFont("Microsoft YaHei", 7));
    for (int i = 0; i < m_slices.size(); i++) {
        QColor c = i < m_colors.size() ? m_colors[i] : Qt::gray;
        p.setBrush(c); p.setPen(Qt::NoPen);
        p.drawRect(width() - 100, ly, 12, 12);
        p.setPen(Qt::black);
        p.drawText(width() - 84, ly + 10, QString("%1 (%2%)").arg(m_slices[i].first).arg((int)(m_slices[i].second / total * 100)));
        ly += 18;
    }
}

// ========== BarChart: QPainter自绘柱状图 ==========
BarChart::BarChart(QWidget *parent) : QWidget(parent) { setMinimumSize(240, 150); }
void BarChart::setData(const QVector<QPair<QString, int>>& bars, const QColor& color) {
    m_bars = bars; m_color = color; update();
}
void BarChart::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    if (m_bars.isEmpty()) { p.setPen(Qt::gray); p.drawText(rect(), Qt::AlignCenter, "暂无数据"); return; }

    int margin_left = 40, margin_right = 10, margin_top = 20, margin_bottom = 40;
    int plotW = width() - margin_left - margin_right;
    int plotH = height() - margin_top - margin_bottom;

    // 求最大值
    int maxVal = 1;
    for (auto& b : m_bars) if (b.second > maxVal) maxVal = b.second;

    // 网格
    p.fillRect(rect(), QColor(250, 250, 255));
    p.setPen(QPen(QColor(220, 220, 230), 1));
    for (int i = 0; i <= 4; i++) {
        int y = margin_top + plotH * i / 4;
        p.drawLine(margin_left, y, width() - margin_right, y);
    }
    p.setPen(QPen(Qt::darkGray, 2));
    p.drawLine(margin_left, margin_top, margin_left, height() - margin_bottom);
    p.drawLine(margin_left, height() - margin_bottom, width() - margin_right, height() - margin_bottom);

    // 柱子
    if (m_bars.isEmpty()) return;
    float barW = (float)plotW / m_bars.size() * 0.7f;
    float gap = (float)plotW / m_bars.size() * 0.3f;
    for (int i = 0; i < m_bars.size(); i++) {
        int barH = (int)((float)m_bars[i].second / maxVal * plotH);
        int bx = margin_left + (int)((barW + gap) * i + gap / 2);
        int by = height() - margin_bottom - barH;
        p.setBrush(m_color); p.setPen(Qt::NoPen);
        p.drawRoundedRect(bx, by, (int)barW, barH, 3, 3);
        // 数值标注
        p.setPen(Qt::black);
        p.setFont(QFont("Monospace", 6));
        p.drawText(bx - 5, by - 5, QString::number(m_bars[i].second));
        // X轴标签
        p.drawText(bx - 10, height() - 5, m_bars[i].first);
    }
}

// ========== HistoryPage ==========
HistoryPage::HistoryPage(QWidget *parent) : QWidget(parent) {
    setupUi();
    initTable();
    refreshTable();
    refreshStats();
}

void HistoryPage::setupUi() {
    QVBoxLayout* main = new QVBoxLayout(this);
    main->setSpacing(5);
    main->setContentsMargins(8, 6, 8, 6);

    QLabel* title = new QLabel("缺陷历史记录与统计分析");
    title->setStyleSheet("font-size:15px; font-weight:bold; color:#333;");
    main->addWidget(title);

    // Tab: 历史列表 / 统计分析
    tab_widget_ = new QTabWidget();

    // ===== Tab 0: 历史记录列表 =====
    QWidget* listTab = new QWidget();
    QVBoxLayout* listLayout = new QVBoxLayout(listTab);

    // 筛选栏
    QGroupBox* filterBox = new QGroupBox("筛选条件");
    filterBox->setStyleSheet("QGroupBox{font-weight:bold;padding:6px;border:1px solid #ddd;border-radius:4px;}");
    QHBoxLayout* fl = new QHBoxLayout(filterBox);
    fl->addWidget(new QLabel("类型:")); classFilter_ = new QLineEdit; classFilter_->setPlaceholderText("输入类型筛选"); classFilter_->setFixedWidth(100); fl->addWidget(classFilter_);
    fl->addWidget(new QLabel("等级:")); levelFilter_ = new QComboBox; levelFilter_->addItems({"全部","轻微","一般","严重"}); fl->addWidget(levelFilter_);
    fl->addWidget(new QLabel("开始:")); startDate_ = new QDateEdit(QDate::currentDate().addDays(-7)); startDate_->setCalendarPopup(true); startDate_->setDisplayFormat("yyyy-MM-dd"); fl->addWidget(startDate_);
    fl->addWidget(new QLabel("结束:")); endDate_ = new QDateEdit(QDate::currentDate()); endDate_->setCalendarPopup(true); endDate_->setDisplayFormat("yyyy-MM-dd"); fl->addWidget(endDate_);
    queryBtn_=new QPushButton("查询"); queryBtn_->setStyleSheet("QPushButton{padding:5px 10px;background:#4169E1;color:#fff;border-radius:4px;}"); connect(queryBtn_,&QPushButton::clicked,this,&HistoryPage::onQueryClicked); fl->addWidget(queryBtn_);
    exportBtn_=new QPushButton("导出CSV"); exportBtn_->setStyleSheet("QPushButton{padding:5px 10px;background:#2E8B57;color:#fff;border-radius:4px;}"); connect(exportBtn_,&QPushButton::clicked,this,&HistoryPage::onExportClicked); fl->addWidget(exportBtn_);
    clearBtn_=new QPushButton("清空"); clearBtn_->setStyleSheet("QPushButton{padding:5px 10px;background:#DC143C;color:#fff;border-radius:4px;}"); connect(clearBtn_,&QPushButton::clicked,this,&HistoryPage::onClearClicked); fl->addWidget(clearBtn_);
    fl->addStretch();
    listLayout->addWidget(filterBox);

    table_ = new QTableWidget();
    table_->setStyleSheet("QTableWidget{border:1px solid #ddd;gridline-color:#eee;}");
    table_->setAlternatingRowColors(true);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    listLayout->addWidget(table_, 1);
    tab_widget_->addTab(listTab, "历史记录");

    // ===== Tab 1: 统计分析 =====
    QWidget* statsTab = new QWidget();
    QVBoxLayout* statsLayout = new QVBoxLayout(statsTab);
    stats_summary_ = new QLabel("统计摘要");
    stats_summary_->setStyleSheet("font-size:12px;font-weight:bold;color:#333;padding:4px;");
    statsLayout->addWidget(stats_summary_);

    QHBoxLayout* chartRow = new QHBoxLayout();
    QGroupBox* pieBox = new QGroupBox("缺陷等级分布");
    pieBox->setStyleSheet("QGroupBox{font-weight:bold;padding:6px;border:1px solid #ddd;border-radius:4px;}");
    QVBoxLayout* pieLay = new QVBoxLayout(pieBox);
    pie_chart_ = new PieChart(); pieLay->addWidget(pie_chart_);
    chartRow->addWidget(pieBox);

    QGroupBox* barBox = new QGroupBox("近7天缺陷趋势");
    barBox->setStyleSheet("QGroupBox{font-weight:bold;padding:6px;border:1px solid #ddd;border-radius:4px;}");
    QVBoxLayout* barLay = new QVBoxLayout(barBox);
    bar_chart_ = new BarChart(); barLay->addWidget(bar_chart_);
    chartRow->addWidget(barBox);
    statsLayout->addLayout(chartRow);
    statsLayout->addStretch();
    tab_widget_->addTab(statsTab, "统计分析");

    main->addWidget(tab_widget_, 1);
}

void HistoryPage::initTable() {
    QStringList h = {"ID","检测时间","缺陷类型","置信度","等级","X","Y","W","H","图片路径"};
    table_->setColumnCount(h.size()); table_->setHorizontalHeaderLabels(h);
    table_->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    table_->horizontalHeader()->setStretchLastSection(true);
    table_->setColumnWidth(0, 35); table_->setColumnWidth(1, 130); table_->setColumnWidth(2, 70);
    table_->setColumnWidth(3, 55); table_->setColumnWidth(4, 35);
    table_->verticalHeader()->setDefaultSectionSize(24);
}

void HistoryPage::refreshTable() {
    table_->setRowCount(0);
    QString className = classFilter_->text().trimmed();
    int levelIdx = levelFilter_->currentIndex();
    QDate sd = startDate_->date(), ed = endDate_->date();
    QString sql = "SELECT id,timestamp,class_name,confidence,level,bbox_x,bbox_y,bbox_w,bbox_h,image_path FROM defect_records WHERE 1=1";
    if (!className.isEmpty()) sql += " AND class_name LIKE :cls";
    if (levelIdx > 0)         sql += " AND level = :lvl";
    sql += " AND date(timestamp) >= :sd AND date(timestamp) <= :ed ORDER BY id DESC LIMIT 500";
    QSqlQuery q; q.prepare(sql);
    if (!className.isEmpty()) q.bindValue(":cls","%"+className+"%");
    if (levelIdx > 0)         q.bindValue(":lvl", levelIdx-1);
    q.bindValue(":sd", sd.toString("yyyy-MM-dd")); q.bindValue(":ed", ed.toString("yyyy-MM-dd"));
    if (!q.exec()) { QMessageBox::warning(this,"查询失败",q.lastError().text()); return; }
    int row=0;
    while (q.next()) {
        table_->insertRow(row);
        table_->setItem(row,0,new QTableWidgetItem(q.value("id").toString()));
        table_->setItem(row,1,new QTableWidgetItem(q.value("timestamp").toString()));
        table_->setItem(row,2,new QTableWidgetItem(q.value("class_name").toString()));
        table_->setItem(row,3,new QTableWidgetItem(QString::number(q.value("confidence").toDouble(),'f',2)));
        int lv=q.value("level").toInt();
        QTableWidgetItem* lvi=new QTableWidgetItem(lv==2?"严重":(lv==1?"一般":"轻微"));
        lvi->setForeground(lv==2?QColor(220,20,60):(lv==1?QColor(255,140,0):QColor(100,100,100)));
        table_->setItem(row,4,lvi);
        table_->setItem(row,5,new QTableWidgetItem(q.value("bbox_x").toString()));
        table_->setItem(row,6,new QTableWidgetItem(q.value("bbox_y").toString()));
        table_->setItem(row,7,new QTableWidgetItem(q.value("bbox_w").toString()));
        table_->setItem(row,8,new QTableWidgetItem(q.value("bbox_h").toString()));
        table_->setItem(row,9,new QTableWidgetItem(q.value("image_path").toString()));
        row++;
    }
}

void HistoryPage::refreshStats() {
    // 当日统计
    auto stats = DBManager::instance().getDefectStats();
    stats_summary_->setText(QString("今日共检测 %1 个缺陷 | 严重 %2 | 一般 %3 | 轻微 %4")
        .arg(stats.totalCount).arg(stats.seriousCount).arg(stats.normalCount).arg(stats.lightCount));

    // 饼图数据
    QVector<QPair<QString, float>> pieData;
    QVector<QColor> pieColors;
    if (stats.seriousCount > 0) { pieData.append({"严重", (float)stats.seriousCount}); pieColors.append(QColor(220,20,60)); }
    if (stats.normalCount > 0)  { pieData.append({"一般", (float)stats.normalCount});   pieColors.append(QColor(255,140,0)); }
    if (stats.lightCount > 0)   { pieData.append({"轻微", (float)stats.lightCount});    pieColors.append(QColor(128,128,128)); }
    if (pieData.isEmpty())      { pieData.append({"无数据", 1.0f}); pieColors.append(QColor(180,180,180)); }
    pie_chart_->setData(pieData, pieColors);

    // 7天柱状图
    QVector<QPair<QString, int>> barData;
    for (int i = 6; i >= 0; i--) {
        QDate d = QDate::currentDate().addDays(-i);
        auto dayStats = DBManager::instance().getDefectStats(); // Simplified: single-day
        Q_UNUSED(dayStats);
        QSqlQuery q;
        q.prepare("SELECT COUNT(*) FROM defect_records WHERE date(timestamp)=:d");
        q.bindValue(":d", d.toString("yyyy-MM-dd"));
        int cnt = 0;
        if (q.exec() && q.next()) cnt = q.value(0).toInt();
        barData.append({d.toString("MM-dd"), cnt});
    }
    bar_chart_->setData(barData, QColor(65, 105, 225));
}

void HistoryPage::onQueryClicked() { refreshTable(); refreshStats(); }
void HistoryPage::onExportClicked() {
    if (table_->rowCount()==0){QMessageBox::warning(this,"导出失败","没有可导出的数据");return;}
    QString path=QFileDialog::getSaveFileName(this,"导出CSV",QString("defect_export_%1.csv").arg(QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss")),"CSV Files (*.csv)");
    if(path.isEmpty())return;
    QFile file(path); if(!file.open(QIODevice::WriteOnly|QIODevice::Text)){QMessageBox::critical(this,"错误",file.errorString());return;}
    QTextStream out(&file); out.setCodec("UTF-8"); out<<"\xEF\xBB\xBF";
    QStringList hdrs; for(int c=0;c<table_->columnCount();c++) hdrs<<table_->horizontalHeaderItem(c)->text();
    out<<hdrs.join(",")<<"\n";
    for(int r=0;r<table_->rowCount();r++){QStringList rd; for(int c=0;c<table_->columnCount();c++){QString t=table_->item(r,c)?table_->item(r,c)->text():""; if(t.contains(",")||t.contains("\"")) t="\""+t.replace("\"","\"\"")+"\""; rd<<t;} out<<rd.join(",")<<"\n";}
    file.close(); QMessageBox::information(this,"导出成功",QString("已导出 %1 条记录").arg(table_->rowCount()));
}
void HistoryPage::onClearClicked() {
    if(table_->rowCount()==0){QMessageBox::information(this,"提示","没有可清空的记录");return;}
    if(QMessageBox::question(this,"确认清空",QString("确定删除全部 %1 条记录吗？").arg(table_->rowCount()),QMessageBox::Yes|QMessageBox::No)!=QMessageBox::Yes) return;
    QSqlQuery q; q.exec("DELETE FROM defect_records"); refreshTable(); refreshStats();
}
