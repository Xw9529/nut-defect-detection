// 【优化P2-1】RGA硬件渲染控件完整实现
//   - Framebuffer mmap映射 + RGA NV12→RGBA转换 + 直接上屏
//   - x86 Mock模式自动降级为QPainter软渲染
//   - RGA初始化失败不会导致崩溃，自动回退

#include "rga_render.h"
#if defined(RK3588_PLATFORM) && !defined(MOCK_MODE)
#include <cstddef>
#include <im2d.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <linux/fb.h>
#endif
#include <QPainter>
#include <QResizeEvent>
#include <cstring>
#include <QDebug>

RGAVideoWidget::RGAVideoWidget(QWidget *parent)
    : QWidget(parent)
{
    setAttribute(Qt::WA_OpaquePaintEvent);
    setMinimumSize(500, 280);
}

RGAVideoWidget::~RGAVideoWidget() {
#if defined(RK3588_PLATFORM) && !defined(MOCK_MODE)
    /* 修复P1-17：使用initFramebuffer()中保存的实际mmap大小m_fbSize，
     *   替代硬编码的1920*1080*4，确保任意分辨率Framebuffer正确munmap。 */
    if (m_fbMem && m_fbMem != MAP_FAILED) {
        munmap(m_fbMem, m_fbSize > 0 ? m_fbSize : 0);
        m_fbMem = nullptr;
    }
    if (m_fbFd >= 0) {
        ::close(m_fbFd);
        m_fbFd = -1;
    }
#endif
    m_hwReady = false;
}

bool RGAVideoWidget::initFramebuffer(const QString& fbDevice) {
#if defined(RK3588_PLATFORM) && !defined(MOCK_MODE)
    m_fbFd = open(fbDevice.toLocal8Bit().constData(), O_RDWR);
    if (m_fbFd < 0) {
        qWarning() << "[RGA Render] 无法打开" << fbDevice << ", 降级为软渲染";
        return false;
    }

    struct fb_var_screeninfo vinfo;
    if (ioctl(m_fbFd, FBIOGET_VSCREENINFO, &vinfo) < 0) {
        qWarning() << "[RGA Render] 获取Framebuffer信息失败, 降级为软渲染";
        ::close(m_fbFd); m_fbFd = -1;
        return false;
    }

    int fbSize = vinfo.yres_virtual * vinfo.xres_virtual * vinfo.bits_per_pixel / 8;
    m_fbSize = fbSize;  /* 修复P1-17：保存实际mmap大小，析构时使用而非硬编码1920*1080*4 */
    m_fbMem = (uint8_t*)mmap(nullptr, fbSize, PROT_READ | PROT_WRITE,
                              MAP_SHARED, m_fbFd, 0);
    if (m_fbMem == MAP_FAILED) {
        qWarning() << "[RGA Render] mmap Framebuffer失败, 降级为软渲染";
        ::close(m_fbFd); m_fbFd = -1; m_fbMem = nullptr;
        return false;
    }

    m_hwReady = true;
    qInfo() << "[RGA Render] Framebuffer初始化成功:" << vinfo.xres << "x" << vinfo.yres;
    return true;
#else
    Q_UNUSED(fbDevice);
    qInfo() << "[RGA Render] x86 Mock模式: RGA不可用, 使用软渲染";
    return false;
#endif
}

void RGAVideoWidget::PaintFrame(unsigned char* rgb_data, int width, int height) {
#if defined(RK3588_PLATFORM) && !defined(MOCK_MODE)
    if (!m_hwReady || !m_fbMem || !rgb_data) return;

    QMutexLocker lock(&m_frameMutex);
    rga_buffer_t src, dst;
    memset(&src, 0, sizeof(src));
    memset(&dst, 0, sizeof(dst));

    // [Fix C-5] 源格式从RK_FORMAT_YCbCr_420_SP改为RK_FORMAT_RGB_888:
    //   全流水线(采集→预处理→推理→后处理)统一使用RGB888，原NV12硬编码
    //   会导致RGA将RGB888误解释为NV12 → 画面完全损坏。
    src.vir_addr = rgb_data;
    src.width    = width;
    src.height   = height;
    src.wstride  = width;
    src.format   = RK_FORMAT_RGB_888;

    dst.vir_addr = m_fbMem;
    dst.width    = this->width();
    dst.height   = this->height();
    dst.wstride  = this->width();
    dst.format   = RK_FORMAT_RGBA_8888;

    IM_STATUS ret = imresize(src, dst);
    if (ret != IM_STATUS_SUCCESS) {
        qWarning() << "[RGA Render] imresize 失败, status=" << ret;
    }
#else
    Q_UNUSED(rgb_data); Q_UNUSED(width); Q_UNUSED(height);
#endif
}

void RGAVideoWidget::PaintFrameSoftware(const QImage& image) {
    if (image.isNull()) return;
    QMutexLocker lock(&m_frameMutex);
    m_fallbackFrame = image.copy();
    update();  // 触发 paintEvent
}

void RGAVideoWidget::paintEvent(QPaintEvent *event) {
    Q_UNUSED(event);
    QPainter painter(this);

    if (m_hwReady) {
        // RGA已直接写入Framebuffer，Qt仅绘制提示文字
        painter.fillRect(rect(), Qt::black);
        painter.setPen(QColor(0, 255, 0, 80));
        painter.setFont(QFont("Monospace", 10));
        painter.drawText(rect().adjusted(10, 10, -10, -10),
                         Qt::AlignTop | Qt::AlignLeft, "RGA HW Render Active");
    } else {
        // 软件渲染回退
        QMutexLocker lock(&m_frameMutex);
        if (!m_fallbackFrame.isNull()) {
            QImage scaled = m_fallbackFrame.scaled(size(), Qt::KeepAspectRatio,
                                                   Qt::SmoothTransformation);
            int x = (width() - scaled.width()) / 2;
            int y = (height() - scaled.height()) / 2;
            painter.drawImage(x, y, scaled);
        } else {
            painter.fillRect(rect(), QColor(30, 30, 30));
            painter.setPen(Qt::gray);
            painter.drawText(rect(), Qt::AlignCenter, "等待视频流...");
        }
    }
}

void RGAVideoWidget::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    // Framebuffer模式下RGA直接写入新尺寸，无需额外操作
    update();
}
