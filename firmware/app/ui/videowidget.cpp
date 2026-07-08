#include "videowidget.h"
#include "common/data_structs.h"
#include "common/serialization_utils.h"
#include <QDebug>
#include <QPainter>
#include <QPen>
#include <QFont>

// Pimpl：持有 QList<DetectionBox>，隔离 data_structs.h 对 moc 的污染
struct VideoWidgetPrivate {
    QList<DetectionBox> results;
    // [Phase5-Task3.1] 轨迹回放：保存最近30帧检测结果，历史框半透明叠加
    QList<QList<DetectionBox>> history;  // 环形缓冲区，最多30帧
    static constexpr int MAX_HISTORY = 30;
};

VideoWidget::VideoWidget(QWidget *parent)
    : QWidget(parent)
    , d(new VideoWidgetPrivate)
{
    setMinimumSize(500, 280);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}

VideoWidget::~VideoWidget()
{
    delete d;
}

void VideoWidget::setFrameAndResults(const QImage& frame, const QByteArray& resultsData)
{
    // 反序列化检测框列表
    d->results = bytesToDetectionBoxList(resultsData);

    // [Phase5-Task3.1] 轨迹回放：保存当前帧检测结果到环形历史缓冲区
    if (!d->results.isEmpty()) {
        d->history.append(d->results);
        if (d->history.size() > d->MAX_HISTORY) {
            d->history.removeFirst();
        }
    }

    static int vw_cnt=0; if(++vw_cnt%60==0) qDebug() << "[VideoWidget] 收到帧，尺寸:" << frame.size()
             << "检测框数:" << d->results.size() << "历史帧数:" << d->history.size();

    // [Fix S-5] QImage隐式共享+Qt::QueuedConnection已保证数据安全，移除冗余deep copy
    m_currentFrame = frame;  // 隐式共享，仅引用计数递增
    m_cachedScaled = QImage();  // [Fix M-8] 新帧到达时失效缩放缓存
    update();  // 触发 paintEvent 重绘
}

void VideoWidget::clearFrame()
{
    m_currentFrame = QImage();
    m_cachedScaled = QImage();  // [Fix M-8] 清空缩放缓存
    d->results.clear();
    d->history.clear();  // [Phase5-Task3.1] 清空轨迹历史
    update();
}

void VideoWidget::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event)
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);

    if (!m_currentFrame.isNull()) {
        // [Fix M-8] 缩放缓存：仅源帧尺寸或控件尺寸变化时重新缩放，避免30fps下CPU持续缩放
        QSize curSrcSize = m_currentFrame.size();
        QSize curWgtSize = this->size();
        if (m_cachedScaled.isNull() || m_lastSrcSize != curSrcSize || m_lastWidgetSize != curWgtSize) {
            m_cachedScaled = m_currentFrame.scaled(curWgtSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            m_lastSrcSize = curSrcSize;
            m_lastWidgetSize = curWgtSize;
        }
        int x = (width() - m_cachedScaled.width()) / 2;
        int y = (height() - m_cachedScaled.height()) / 2;
        painter.drawImage(x, y, m_cachedScaled);

        // 计算缩放比例
        float scaleX = (float)m_cachedScaled.width() / m_currentFrame.width();
        float scaleY = (float)m_cachedScaled.height() / m_currentFrame.height();

        // [Phase5-Task3.1] 轨迹回放：绘制历史检测框（半透明，逐渐淡出）
        int histCount = d->history.size();
        for (int h = 0; h < histCount; h++) {
            float ageRatio = (float)(h + 1) / histCount;  // 0=最新, 1=最旧
            int alpha = (int)(60 * (1.0f - ageRatio));    // 最新60→最旧0
            if (alpha <= 0) continue;

            for (const auto& histBox : d->history[h]) {
                QColor histColor;
                switch (histBox.class_id) {
                    case 0: histColor = QColor(220, 20, 60, alpha);   break;  // scratch=红
                    case 1: histColor = QColor(255, 200, 0, alpha);   break;  // chip=黄
                    case 2: histColor = QColor(30, 144, 255, alpha);  break;  // stain=蓝
                    default:histColor = QColor(128, 128, 128, alpha); break;
                }
                QRect histRect(
                    x + (int)(histBox.box.x() * scaleX),
                    y + (int)(histBox.box.y() * scaleY),
                    (int)(histBox.box.width() * scaleX),
                    (int)(histBox.box.height() * scaleY)
                );
                painter.setPen(QPen(histColor, 1, Qt::DotLine));
                painter.drawRect(histRect);
            }
        }

        // [Phase5-Task3.2] 绘制当前帧检测框：分类别颜色 + 置信度数值
        QFont font("Microsoft YaHei", 9);
        painter.setFont(font);

        for (const auto& box : d->results) {
            // [BuildFix] 移除 LIGHT 等级完全不可见的硬限制。
            //   原逻辑: box.level < NORMAL → continue → LIGHT 框永不可见
            //   问题: NORMAL 要求 conf≥0.35 且 area≥900, 一个 conf=0.60 area=500
            //   的真缺陷会被判为 LIGHT → UI 上完全看不到 → 用户误以为模型无输出
            //   新逻辑: 按等级分层渲染 — SERIOUS(粗红实线), NORMAL(黄/蓝实线),
            //   LIGHT(细灰虚线+低透明度), 保留视觉区分但不再隐藏 LIGHT 框
            DefectLevel renderLevel = box.level;
            QColor color;
            int penWidth;
            Qt::PenStyle penStyle;
            int alpha;

            switch (box.class_id) {
                case 0: color = QColor(220, 20, 60);    break;  // scratch 划痕=红
                case 1: color = QColor(255, 200, 0);    break;  // chip    崩边=黄
                case 2: color = QColor(30, 144, 255);   break;  // stain   锈蚀=蓝
                default:color = QColor(128, 128, 128);  break;
            }

            switch (renderLevel) {
                case DefectLevel::SERIOUS:
                    penWidth = 4; penStyle = Qt::SolidLine; alpha = 240; break;
                case DefectLevel::NORMAL:
                    penWidth = 2; penStyle = Qt::SolidLine; alpha = 200; break;
                default: // LIGHT
                    penWidth = 1; penStyle = Qt::DotLine;   alpha = 100; break;
            }
            color.setAlpha(alpha);

            // 缺陷等级叠加线宽：SERIOUS加粗
            QRect scaledBox(
                x + (int)(box.box.x() * scaleX),
                y + (int)(box.box.y() * scaleY),
                (int)(box.box.width() * scaleX),
                (int)(box.box.height() * scaleY)
            );

            // 缩放后最小线宽保护：防止缩太小导致线宽<1px不可见
            penWidth = qMax(penWidth, (int)(2.5f / qMin(scaleX, scaleY)));
            QPen pen(color, penWidth, penStyle);
            painter.setPen(pen);
            painter.drawRect(scaledBox);

            // 标签背景：类别名 + 置信度(2位小数)
            QString label = QString("%1 %2")
                .arg(box.className)
                .arg(box.confidence, 0, 'f', 2);
            QFontMetrics fm(font);
            int labelW = fm.horizontalAdvance(label) + 8;
            int labelH = 18;
            int labelY = scaledBox.y() - labelH;
            if (labelY < 0) labelY = scaledBox.y();  // 贴顶时放到框内顶部

            painter.fillRect(scaledBox.x(), labelY, labelW, labelH, color);
            painter.setPen(Qt::white);
            painter.drawText(scaledBox.x() + 4, labelY + 13, label);

            // 缺陷等级标记
            QString levelTag;
            switch (box.level) {
                case DefectLevel::SERIOUS: levelTag = "◆"; break;
                case DefectLevel::NORMAL:  levelTag = "●"; break;
                default:                   levelTag = "○"; break;
            }
            painter.drawText(scaledBox.x() + labelW + 2, labelY + 13, levelTag);
        }
    } else {
        painter.fillRect(rect(), QColor(30, 30, 30));
        painter.setPen(QColor(180, 180, 180));
        QFont font("Microsoft YaHei", 14);
        painter.setFont(font);
        painter.drawText(rect(), Qt::AlignCenter, "等待视频流...");
    }
}
