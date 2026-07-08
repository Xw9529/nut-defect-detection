#ifndef RGA_RENDER_H
#define RGA_RENDER_H

// RGA硬件加速渲染控件 — framebuffer映射 + ARM渲染管线接入
#include <QWidget>
#include <QMutex>    // 帧缓存互斥锁
#include <QImage>
#include <QString>

class RGAVideoWidget : public QWidget {
    Q_OBJECT
public:
    explicit RGAVideoWidget(QWidget *parent = nullptr);
    ~RGAVideoWidget() override;

    // 初始化Framebuffer映射（打开 /dev/fb0 或外部传入映射地址）
    bool initFramebuffer(const QString& fbDevice = "/dev/fb0");

    // [Fix C-5] 使用RGA直写Framebuffer渲染RGB帧（ARM RK3588硬件加速路径）
    //   全流水线统一RGB888，源格式与PaintFrameSoftware输入对齐
    void PaintFrame(unsigned char* rgb_data, int width, int height);

    // 软件渲染回退（x86 Mock或RGA不可用时）：绘制RGB帧数据
    void PaintFrameSoftware(const QImage& image);

    bool isHardwareReady() const { return m_hwReady; }

protected:
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    unsigned char* m_fbMem = nullptr;   // Framebuffer mmap映射地址
    int            m_fbFd  = -1;        // /dev/fb0 文件描述符
    int            m_fbSize = 0;        /* 修复P1-17：记录实际mmap大小，析构时使用 */
    bool           m_hwReady = false;   // RGA硬件就绪标志
    QImage         m_fallbackFrame;     // 软件回退帧缓存
    QMutex         m_frameMutex;        // 帧缓存互斥锁
};

#endif // RGA_RENDER_H
