#ifndef VIDEOWIDGET_H
#define VIDEOWIDGET_H

#include <QWidget>
#include <QImage>
#include <QByteArray>

// 前向声明（完整定义在 data_structs.h，仅供 .cpp 使用）
struct VideoWidgetPrivate;

// 视频显示控件：渲染实时画面和检测框叠加
class VideoWidget : public QWidget {
    Q_OBJECT
public:
    explicit VideoWidget(QWidget *parent = nullptr);
    ~VideoWidget() override;

    // 接收序列化的检测框数据（由信号槽传递字节流）
    void setFrameAndResults(const QImage& frame, const QByteArray& resultsData);
    void clearFrame();

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    QImage m_currentFrame;
    // [Fix M-8] 缩放缓存：仅在源帧或控件尺寸变化时重新缩放，避免paintEvent每帧CPU缩放
    QImage m_cachedScaled;
    QSize  m_lastSrcSize;
    QSize  m_lastWidgetSize;
    VideoWidgetPrivate* d;  // pimpl: 持有 QList<DetectionBox>，隔离 data_structs.h 依赖
};

#endif // VIDEOWIDGET_H
