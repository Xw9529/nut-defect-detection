#include "camerathread.h"
#include "common/data_structs.h"
#include "common/shared_buffer.h"
#include "utils/config_manager.h"
#include "utils/rga_utils.h"
#include <QDateTime>
#include <QDebug>
// ====== [FIX] 用 #ifdef MOCK_MODE / #ifndef MOCK_MODE 替代 __aarch64__ 守卫 ======
// Mock 模式 (x86_64): OpenCV 模拟采集; 不引入 RGA/V4L2 硬件头，保证编译通过
// 非Mock模式 (ARM): V4L2 原生抓帧 + RGA 硬件格式转换，完整硬件加速链路
#ifdef MOCK_MODE
#include <opencv2/videoio.hpp>
#include <opencv2/imgproc.hpp>
#endif
#ifndef MOCK_MODE
#include <linux/videodev2.h>
#include <im2d.h>
#include <rga/rga.h>
#endif
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <poll.h>
#include <cstring>
#include <cerrno>    // [Fix S-7] errno for poll error diagnostics
#include <vector>    // [Fix F-1] std::vector 替代固定数组
#include "common/debug_utils.h"  // [白盒验证] 统一格式调试日志

// =====================================================================
// Pimpl: 硬件平台专属成员（隔离 moc 对 V4L2/OpenCV/STL 头文件的扫描）
// [Fix F-1] m_camBuf/m_camVirtAddr 改为动态 vector，消除 m_bufCount>4 时的栈溢出风险
// =====================================================================
struct CameraThreadPrivate {
#ifndef MOCK_MODE  // [FIX] 原 __aarch64__ → 统一使用 MOCK_MODE 宏守卫
    int m_camFd = -1;
    std::vector<struct v4l2_buffer> m_camBuf;
    std::vector<void*> m_camVirtAddr;
    uint8_t* m_rgbBuffer = nullptr;
#else
    cv::VideoCapture m_cap;
    uint8_t* m_x86RgbBuf = nullptr;   // [Fix M-14] x86路径复用RGB缓冲区，避免每帧malloc/free
    int      m_x86RgbBufSize = 0;     // [Fix M-14] 当前分配容量，用于按需扩容
#endif
};

CameraThread::CameraThread(QObject *parent) : QThread(parent) {
    d_ptr = new CameraThreadPrivate();
    // 从配置文件读取参数，无配置则用默认值
    m_camWidth = ConfigManager::instance().getValue("Camera/Width", 1280).toInt();
    m_camHeight = ConfigManager::instance().getValue("Camera/Height", 720).toInt();
    m_camDevice = ConfigManager::instance().getValue("Camera/Device", "/dev/video21").toString();
    m_bufCount = ConfigManager::instance().getValue("Camera/BufferCount", 4).toInt();
}

CameraThread::~CameraThread() {
    stop();
    /* 修复P0-6：移除terminate()调用，避免terminate导致的mutex永久锁定和V4L2设备状态异常。
     *   terminate()在任意点异步终止线程，若线程正持有m_frameMutex或m_reconnectMutex，
     *   互斥锁将永久锁定导致死锁。且V4L2的mmap缓冲区可能处于不一致状态。
     *   改为：stop()已执行requestInterruption()+wakeAll()+wait(3000)，若线程仍未退出，
     *   接受d_ptr内存泄漏但不崩溃，因为内存泄漏远优于undefined behavior。 */
    if (isRunning()) {
        qCritical() << "[摄像头] P0-6修复：线程在stop()后仍未退出，"
                     << "放弃d_ptr释放以避免mutex死锁和V4L2状态异常(内存泄漏可控)";
        return;
    }
    delete static_cast<CameraThreadPrivate*>(d_ptr);
    d_ptr = nullptr;
}

void CameraThread::stop() {
    m_running.storeRelaxed(0);
    // [Fix F-9] quit() 对覆盖run()的QThread无效，改用requestInterruption()
    requestInterruption();
    m_frameCond.wakeAll();
    // [Fix M-2] 唤醒重连忙等，避免stop()被100ms×50轮=5秒重连延迟阻塞
    m_reconnectCond.wakeAll();
    // 唤醒下游预处理线程，避免其阻塞在 tryPopWithTimeout 上
    if (m_outputBuffer) {
        m_outputBuffer->clear();
    }
    wait(3000);
}

bool CameraThread::isInitOk() const {
    return m_initOk.loadRelaxed() != 0;
}

bool CameraThread::getLatestFrame(QImage& frame) {
    QMutexLocker locker(&m_frameMutex);
    if (!m_hasNewFrame) {
        return false;
    }
    frame = m_latestFrame;
    m_hasNewFrame = false;
    return true;
}

void CameraThread::run() {
    m_running.storeRelaxed(1);
    /* 竞赛优化：摄像头采集线程设置最高优先级，确保高负载下不丢帧。
     *   QThread::TimeCriticalPriority → 与音频/视频采集同级，优先于推理/后处理。 */
    setPriority(QThread::TimeCriticalPriority);
    emit logMessage("[摄像头] 采集线程启动(优先级=TimeCritical)，正在初始化USB UVC摄像头...");

    while (m_running.loadRelaxed() && !isInterruptionRequested()) {  // [Fix F-9] 双重退出机制
        if (!initCamera()) {
            emit cameraStatusChanged(false, "摄像头初始化失败");
            emit logMessage("[摄像头] 初始化失败，5秒后尝试重连...");
            // [Fix M-2] QWaitCondition可中断等待替代50×100ms忙等，stop()可即时唤醒
            {
                QMutexLocker lock(&m_reconnectMutex);
                m_reconnectCond.wait(&m_reconnectMutex, 5000);
            }
            continue;
        }

        emit cameraStatusChanged(true, "摄像头连接成功");
        emit logMessage(QString("[摄像头] 初始化完成，分辨率 %1x%2，格式 YUYV").arg(m_camWidth).arg(m_camHeight));

        auto* d = static_cast<CameraThreadPrivate*>(d_ptr);

        // 采集主循环
        while (m_running.loadRelaxed() && m_initOk.loadRelaxed()
               && !isInterruptionRequested()) {  // [Fix F-9]
            QImage frameCopy;
            int bufIdx = 0;

#ifndef MOCK_MODE  // [FIX] 原 __aarch64__ → 统一使用 MOCK_MODE 宏守卫
            {
                struct pollfd camPollFd;
                camPollFd.fd = d->m_camFd;
                camPollFd.events = POLLIN;
                // [Fix S-7] 区分poll超时(0)与错误(-1)，错误时输出诊断日志
                int pollRet = poll(&camPollFd, 1, 100);
                if (pollRet == 0) {
                    // Audit Fix: [L-2] poll超时率统计——每300帧打印一次,辅助诊断摄像头帧率是否低于预期
                    static int s_pollTimeoutCount = 0;
                    static int s_pollTotalCount = 0;
                    s_pollTimeoutCount++; s_pollTotalCount++;
                    if (s_pollTotalCount % 300 == 0) {
                        emit logMessage(QString("[摄像头] poll超时率: %1/%2 (%.1f%%) — 帧率预期=%3fps")
                            .arg(s_pollTimeoutCount).arg(s_pollTotalCount)
                            .arg(100.0f * s_pollTimeoutCount / s_pollTotalCount, 0, 'f', 1)
                            .arg(1000.0f / (100.0f + 100.0f * s_pollTimeoutCount / s_pollTotalCount), 0, 'f', 1));
                    }
                    continue;  // 正常超时，无数据就绪
                }
                if (pollRet < 0) {
                    emit logMessage(QString("[摄像头] poll错误, errno=%1").arg(errno));
                    continue;
                }
                if (camPollFd.revents & (POLLERR | POLLNVAL | POLLHUP)) {
                    emit logMessage("[摄像头] 设备异常断开，触发重连流程");
                    m_initOk.storeRelaxed(0);
                    break;
                }

                struct v4l2_buffer buf;
                memset(&buf, 0, sizeof(buf));
                buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
                buf.memory = V4L2_MEMORY_MMAP;
                int ret = ioctl(d->m_camFd, VIDIOC_DQBUF, &buf);
                if (ret < 0) {
                    emit logMessage("[摄像头] 取帧失败，跳过当前帧");
                    continue;
                }
                bufIdx = buf.index;

                // [Fix M-4] RGA格式转换：根据协商的V4L2格式选择合适路径
                //   YUYV/NV12 → RGA硬件格式转换（直接兼容）
                //   MJPEG    → CPU软解JPEG → RGB888（RGA无法处理压缩流）
                // [Fix C-6] QBUF连续失败计数: 超过3次触发重连, 防止V4L2缓冲区饥饿
                static int s_qbufFailCount = 0;
                if (m_camPixelFormat == V4L2_PIX_FMT_MJPEG) {
                    // [P0-Fix] MJPEG分支: V4L2缓冲含JPEG压缩数据，需CPU解码
                    QImage jpegImg = QImage::fromData(
                        (const uchar*)d->m_camVirtAddr[bufIdx],
                        (int)buf.bytesused, "JPEG");
                    if (jpegImg.isNull()) {
                        emit logMessage("[摄像头] MJPEG解码失败, 跳过当前帧");
                        if (ioctl(d->m_camFd, VIDIOC_QBUF, &buf) < 0) {
                            s_qbufFailCount++;
                            emit logMessage(QString("[摄像头] QBUF失败(errno=%1), 连续%2次")
                                .arg(errno).arg(s_qbufFailCount));
                        }
                        continue;
                    }
                    QImage rgbImg = jpegImg.convertToFormat(QImage::Format_RGB888);
                    if (rgbImg.width() != m_camWidth || rgbImg.height() != m_camHeight) {
                        rgbImg = rgbImg.scaled(m_camWidth, m_camHeight,
                                               Qt::IgnoreAspectRatio, Qt::FastTransformation);
                    }
                    memcpy(d->m_rgbBuffer, rgbImg.constBits(),
                           (size_t)m_camWidth * m_camHeight * 3);
                } else {
                    // YUYV / NV12 分支: RGA硬件格式转换
                    int rgaSrcFmt = (m_camPixelFormat == V4L2_PIX_FMT_NV12)
                        ? RK_FORMAT_YCbCr_420_SP : RK_FORMAT_YUYV_422;
                    rga_buffer_t srcBuf = wrapbuffer_virtualaddr(d->m_camVirtAddr[bufIdx],
                                                                  m_camWidth, m_camHeight,
                                                                  rgaSrcFmt);
                    rga_buffer_t dstBuf = wrapbuffer_virtualaddr(d->m_rgbBuffer,
                                                                  m_camWidth, m_camHeight,
                                                                  RK_FORMAT_RGB_888);
                    int rgaRet = imcvtcolor(srcBuf, dstBuf, rgaSrcFmt, RK_FORMAT_RGB_888);
                    if (rgaRet != IM_STATUS_SUCCESS) {
                        emit logMessage(QString("[摄像头] RGA格式转换失败(err=%1), 跳过当前帧")
                                        .arg(rgaRet));
                        if (ioctl(d->m_camFd, VIDIOC_QBUF, &buf) < 0) {
                            s_qbufFailCount++;
                            emit logMessage(QString("[摄像头] QBUF失败(errno=%1), 连续%2次")
                                .arg(errno).arg(s_qbufFailCount));
                        }
                        continue;
                    }
                }

                QImage frame(d->m_rgbBuffer, m_camWidth, m_camHeight,
                             m_camWidth * 3, QImage::Format_RGB888);
                frameCopy = frame.copy();  // 深拷贝

                // [Fix C-6] 使用 DQBUF 返回的局部 buf 进行 QBUF，保留驱动填充的字段
                //   检查返回值: 失败累计≥3次→触发重连防止V4L2缓冲区饥饿
                if (ioctl(d->m_camFd, VIDIOC_QBUF, &buf) < 0) {
                    s_qbufFailCount++;
                    emit logMessage(QString("[摄像头] ⚠️ QBUF入队失败(errno=%1), 连续失败%2次/阈值3")
                        .arg(errno).arg(s_qbufFailCount));
                    if (s_qbufFailCount >= 3) {
                        emit logMessage("[摄像头] ⚠️ QBUF连续失败≥3次! V4L2缓冲区可能已饥饿, 触发重连");
                        m_initOk.storeRelaxed(0);
                        break;
                    }
                    continue;
                }
                s_qbufFailCount = 0;  // [Fix C-6] QBUF成功→重置连续失败计数
            }
#else   // MOCK_MODE: OpenCV 模拟采集
            {
                cv::Mat frame;
                if (!d->m_cap.read(frame)) {
                    m_consecutiveFailures++;  // [Fix M-10] 成员变量替代static，多实例独立计数
                    emit logMessage(QString("[Camera] 读帧失败 (连续%1次)").arg(m_consecutiveFailures));
                    if (m_consecutiveFailures >= 5) {
                        emit logMessage("[Camera] 连续5次读帧失败，触发重连流程");
                        m_initOk.storeRelaxed(0);
                        break;
                    }
                    continue;
                }
                m_consecutiveFailures = 0;  // [Fix M-10]
                emit logMessage(QString("[Camera] 读帧成功，尺寸: %1x%2")
                    .arg(frame.cols).arg(frame.rows));

                // [Fix M-14] 复用RGB缓冲区，按需扩容，避免每帧malloc/free导致堆碎片
                int imgSize = frame.cols * frame.rows * 3;
                if (imgSize > d->m_x86RgbBufSize) {
                    if (d->m_x86RgbBuf) { free(d->m_x86RgbBuf); }
                    d->m_x86RgbBuf = (uint8_t*)malloc(imgSize);
                    d->m_x86RgbBufSize = d->m_x86RgbBuf ? imgSize : 0;
                }
                if (d->m_x86RgbBuf) {
                    RgaImage srcBgr = {frame.data, frame.cols, frame.rows,
                                       (int)frame.step, RgaFormat::BGR888};
                    RgaImage dstRgb = {d->m_x86RgbBuf, frame.cols, frame.rows,
                                       0, RgaFormat::RGB888};
                    RgaUtils::cvtColor(srcBgr, dstRgb, RgaFormat::RGB888);

                    QImage tmp(d->m_x86RgbBuf, frame.cols, frame.rows,
                               frame.cols * 3, QImage::Format_RGB888);
                    frameCopy = tmp.copy();
                }
            }
#endif

            // 封装帧数据 → 写入共享缓冲区（pipeline通道）
            FramePackage frameData;
            frameData.image = frameCopy;
            frameData.timestamp = QDateTime::currentMSecsSinceEpoch();
            frameData.buf_index = bufIdx;
            frameData.frame_id = m_frameIdx;  // [Fix M-1] 帧ID赋值，用于下游日志和跳帧计数
            frameData.is_valid = true;
            // [Fix C-5] 设置相机实际分辨率到帧包，供下游坐标映射使用
            //   若驱动协商后分辨率变更(如1280x720→640x480)，此字段反映真实值
            frameData.cam_w = m_camWidth;
            frameData.cam_h = m_camHeight;

            // 更新最新帧缓存
            {
                QMutexLocker locker(&m_frameMutex);
                m_latestFrame = frameCopy;
                m_hasNewFrame = true;
                m_frameCond.wakeAll();
            }

            // [Fix S-1] frameCaptured信号当前无接收者，保留供外部监控接入时使用
            // emit frameCaptured(frameCopy);

            // 写入共享缓冲区（pipeline通道，预处理线程在此等待）
            // [Fix M-6] 使用move语义避免 FramePackage 深拷贝preprocess_data
            if (m_outputBuffer) {
                m_outputBuffer->pushOverwrite(std::move(frameData));
            }

            // [白盒验证] 统一格式调试日志
            DBG_LOG0(m_frameIdx, "Camera",
                QString("采集完成, %1x%2").arg(frameCopy.width()).arg(frameCopy.height()));

            m_frameIdx++;
        }

        // 释放资源，准备重连或退出
        releaseCamera();
        if (!m_running.loadRelaxed()) break;
    }

    releaseCamera();
    emit cameraStatusChanged(false, "采集线程已停止");
    emit logMessage("[摄像头] 采集线程退出，资源已释放");
}

bool CameraThread::initCamera() {
    releaseCamera();

    auto* d = static_cast<CameraThreadPrivate*>(d_ptr);

#ifndef MOCK_MODE  // [FIX] 原 __aarch64__ → 统一使用 MOCK_MODE 宏守卫
    // [Fix F-1] 限制 V4L2 缓冲区数量范围并动态分配
    const int MAX_V4L2_BUFS = 8;
    if (m_bufCount < 2 || m_bufCount > MAX_V4L2_BUFS) {
        emit errorOccurred(QString("无效的缓冲区数量: %1 (范围: 2-%2)")
            .arg(m_bufCount).arg(MAX_V4L2_BUFS));
        return false;
    }
    d->m_camBuf.resize(m_bufCount);
    d->m_camVirtAddr.resize(m_bufCount);

    int ret;
    // 打开设备
    d->m_camFd = open(m_camDevice.toStdString().c_str(), O_RDWR);
    if (d->m_camFd < 0) {
        emit errorOccurred(QString("打开设备 %1 失败，请检查权限和设备连接").arg(m_camDevice));
        return false;
    }

    // [Fix M-3] 校验设备能力: 必须支持视频采集+流式传输，排除metadata/ISP非采集节点
    {
        struct v4l2_capability cap;
        memset(&cap, 0, sizeof(cap));
        if (ioctl(d->m_camFd, VIDIOC_QUERYCAP, &cap) < 0) {
            emit errorOccurred(QString("%1 无法查询设备能力").arg(m_camDevice));
            close(d->m_camFd);
            d->m_camFd = -1;
            return false;
        }
        if (!(cap.capabilities & V4L2_CAP_VIDEO_CAPTURE)) {
            emit errorOccurred(QString("%1 不支持视频采集 (cap=0x%2)，可能为非采集设备节点")
                .arg(m_camDevice).arg(cap.capabilities, 0, 16));
            close(d->m_camFd);
            d->m_camFd = -1;
            return false;
        }
        if (!(cap.capabilities & V4L2_CAP_STREAMING)) {
            emit errorOccurred(QString("%1 不支持流式传输，无法使用MMAP模式").arg(m_camDevice));
            close(d->m_camFd);
            d->m_camFd = -1;
            return false;
        }
        emit logMessage(QString("[摄像头] 设备: %1, 驱动: %2")
            .arg((const char*)cap.card).arg((const char*)cap.driver));
    }

    // [Fix M-4] 格式协商: 默认强制YUYV(RGA原生兼容)，可选自动降级MJPEG/NV12
    //   USB摄像头在1280×720下: YUYV@10fps(首选), MJPEG@30fps(备选)
    //   YUYV是RGA原生支持的原始像素格式，MJPEG是压缩流(RGA无法直接处理)
    {
        // [P0-Fix] 读取格式策略: prefer_yuyv(默认) 或 auto
        QString fmtStrategy = ConfigManager::instance()
            .getValue("Camera/FormatStrategy", "prefer_yuyv").toString();
        bool preferYuyv = (fmtStrategy == "prefer_yuyv");

        static const quint32 kFormatListYuyv[] = { V4L2_PIX_FMT_YUYV };
        static const char*    kFormatNamesYuyv[] = { "YUYV" };
        static const quint32 kFormatListAuto[]  = {
            V4L2_PIX_FMT_YUYV, V4L2_PIX_FMT_MJPEG, V4L2_PIX_FMT_NV12
        };
        static const char*    kFormatNamesAuto[]  = { "YUYV", "MJPG", "NV12" };

        const quint32* fmtList  = preferYuyv ? kFormatListYuyv : kFormatListAuto;
        const char**   fmtNames = preferYuyv ? kFormatNamesYuyv : kFormatNamesAuto;
        int fmtCount = preferYuyv ? 1 : 3;

        emit logMessage(QString("[摄像头] 格式策略: %1 (尝试%2种格式)")
                        .arg(fmtStrategy).arg(fmtCount));

        bool fmtOk = false;
        struct v4l2_format fmt;
        for (int attempt = 0; attempt < fmtCount; attempt++) {
            memset(&fmt, 0, sizeof(fmt));
            fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            fmt.fmt.pix.width       = m_camWidth;
            fmt.fmt.pix.height      = m_camHeight;
            fmt.fmt.pix.pixelformat = fmtList[attempt];
            fmt.fmt.pix.field       = V4L2_FIELD_NONE;

            ret = ioctl(d->m_camFd, VIDIOC_S_FMT, &fmt);
            if (ret < 0) {
                emit logMessage(QString("[摄像头] %1 格式不支持，尝试下一种...")
                    .arg(fmtNames[attempt]));
                continue;
            }

            // 验证驱动实际生效的格式
            memset(&fmt, 0, sizeof(fmt));
            fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            if (ioctl(d->m_camFd, VIDIOC_G_FMT, &fmt) < 0) {
                emit logMessage(QString("[摄像头] 获取 %1 实际格式失败，尝试下一种...")
                    .arg(fmtNames[attempt]));
                continue;
            }

            if (fmt.fmt.pix.pixelformat == fmtList[attempt]) {
                m_camPixelFormat = fmtList[attempt];
                emit logMessage(QString("[摄像头] 格式协商成功: %1%2")
                    .arg(fmtNames[attempt])
                    .arg(fmtList[attempt] == V4L2_PIX_FMT_MJPEG
                         ? " ⚠️MJPEG需CPU软解码, 建议检查YUYV可用性: v4l2-ctl --list-formats-ext"
                         : ""));
                // [P0-Fix] MJPEG警告：RGA无法处理MJPEG压缩流，采集帧需CPU软解码
                // Audit Fix: [H-5] MJPEG路径性能退化预警: CPU解码增加2~5ms/帧,
                //   系统跳帧和队列深度不做自适应调整,建议运行时监控帧率.
                if (fmtList[attempt] == V4L2_PIX_FMT_MJPEG) {
                    emit logMessage(QString("[摄像头] ⚠️ MJPEG路径: RGA硬件无法处理JPEG压缩数据"));
                    emit logMessage(QString("[摄像头] ⚠️ 性能影响: CPU解码增加2~5ms/帧, 画面质量可能下降"));
                    emit logMessage(QString("[摄像头] ⚠️ [H-5] 建议: 提高SkipFrame到≥4或降低帧率上限以补偿MJPEG解码开销"));
                }
                fmtOk = true;
                break;
            }
        }

        if (!fmtOk) {
            if (preferYuyv) {
                emit errorOccurred(QString("摄像头不支持 YUYV %1x%2 原始格式, "
                    "请检查摄像头规格或将FormatStrategy改为auto启用MJPEG降级")
                    .arg(m_camWidth).arg(m_camHeight));
            } else {
                emit errorOccurred("摄像头不支持 YUYV / MJPG / NV12 任一格式，请更换摄像头");
            }
            close(d->m_camFd);
            d->m_camFd = -1;
            return false;
        }

        // [CRITICAL-4 Fix] 验证驱动实际生效的分辨率，若与预期不符则同步更新全局配置
        if (fmt.fmt.pix.width != (unsigned int)m_camWidth ||
            fmt.fmt.pix.height != (unsigned int)m_camHeight) {
            float devW  = (float)fmt.fmt.pix.width;
            float devH  = (float)fmt.fmt.pix.height;
            float devPctW = qAbs(devW - m_camWidth)  / (float)m_camWidth  * 100.0f;
            float devPctH = qAbs(devH - m_camHeight) / (float)m_camHeight * 100.0f;

            // 偏差>5%时WARNING: 提示下游ROI坐标可能严重偏移
            if (devPctW > 5.0f || devPctH > 5.0f) {
                emit logMessage(QString("[摄像头] ⚠️⚠️ 分辨率协商偏差>5%%! 配置值 %1x%2 → 驱动实际 %3x%4 "
                                        "(偏差W=%.1f%% H=%.1f%%)")
                    .arg(m_camWidth).arg(m_camHeight)
                    .arg((int)devW).arg((int)devH)
                    .arg(devPctW, 0, 'f', 1).arg(devPctH, 0, 'f', 1));
                emit logMessage(QString("[摄像头] ⚠️⚠️ 下游坐标映射可能严重偏移! "
                                        "请调整 [Camera]/Width=%1 Height=%2 匹配摄像头实际规格")
                    .arg((int)devW).arg((int)devH));
            }

            m_camWidth  = (int)devW;
            m_camHeight = (int)devH;

            // [CRITICAL-4 Fix] 回写ConfigManager: 下游模块(ROI/推理)通过ConfigManager
            //   读取的Camera/Width/Height始终与实际采集分辨率一致
            ConfigManager::instance().setValue("Camera/Width",  m_camWidth);
            ConfigManager::instance().setValue("Camera/Height", m_camHeight);
            emit logMessage(QString("[摄像头] 已同步ConfigManager: Camera/Width=%1 Height=%2")
                .arg(m_camWidth).arg(m_camHeight));
        }
    }

    // 请求MMAP缓冲区
    struct v4l2_requestbuffers req;
    memset(&req, 0, sizeof(req));
    req.count  = m_bufCount;
    req.type   = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    req.memory = V4L2_MEMORY_MMAP;
    ret = ioctl(d->m_camFd, VIDIOC_REQBUFS, &req);
    if (ret < 0) {
        emit errorOccurred("请求V4L2缓冲区失败");
        close(d->m_camFd);
        d->m_camFd = -1;
        return false;
    }

    // [M-2 Fix] VIDIOC_REQBUFS后驱动可能分配少于请求的缓冲区数量，
    //   读取req.count获取实际分配数，同步更新m_bufCount和向量大小
    if ((int)req.count < m_bufCount) {
        emit logMessage(QString("[摄像头] 驱动仅分配%1个缓冲区(请求%2个)，已同步调整")
                        .arg(req.count).arg(m_bufCount));
        m_bufCount = (int)req.count;
        d->m_camBuf.resize(m_bufCount);
        d->m_camVirtAddr.resize(m_bufCount);
    }
    if (m_bufCount < 2) {
        emit errorOccurred(QString("V4L2驱动仅分配%1个缓冲区，至少需要2个").arg(m_bufCount));
        releaseCamera();
        return false;
    }

    // 映射每个缓冲区到用户空间
    for (int i = 0; i < (int)d->m_camBuf.size(); i++) {  // [Fix F-1] 动态向量尺寸
        memset(&d->m_camBuf[i], 0, sizeof(d->m_camBuf[i]));
        d->m_camBuf[i].type   = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        d->m_camBuf[i].memory = V4L2_MEMORY_MMAP;
        d->m_camBuf[i].index  = i;
        ret = ioctl(d->m_camFd, VIDIOC_QUERYBUF, &d->m_camBuf[i]);
        if (ret < 0) {
            emit errorOccurred(QString("查询第%1个缓冲区信息失败").arg(i));
            releaseCamera();
            return false;
        }

        // 执行mmap映射
        d->m_camVirtAddr[i] = mmap(NULL, d->m_camBuf[i].length, PROT_READ | PROT_WRITE,
                                     MAP_SHARED, d->m_camFd, d->m_camBuf[i].m.offset);
        if (d->m_camVirtAddr[i] == MAP_FAILED) {
            emit errorOccurred(QString("映射第%1个缓冲区失败").arg(i));
            releaseCamera();
            return false;
        }

        // 缓冲区入队
        ret = ioctl(d->m_camFd, VIDIOC_QBUF, &d->m_camBuf[i]);
        if (ret < 0) {
            emit errorOccurred(QString("第%1个缓冲区入队失败").arg(i));
            releaseCamera();
            return false;
        }
    }

    // 分配RGB格式转换输出缓冲区
    int rgbSize = m_camWidth * m_camHeight * 3;
    d->m_rgbBuffer = (uint8_t*)malloc(rgbSize);
    if (!d->m_rgbBuffer) {
        emit errorOccurred("分配RGB输出缓冲区失败，内存不足");
        releaseCamera();
        return false;
    }
    memset(d->m_rgbBuffer, 0, rgbSize);

    // 启动数据流
    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    ret = ioctl(d->m_camFd, VIDIOC_STREAMON, &type);
    if (ret < 0) {
        emit errorOccurred("启动摄像头数据流失败");
        releaseCamera();
        return false;
    }
#else   // MOCK_MODE: OpenCV 模拟采集
    // x86 OpenCV模拟模式（强制V4L2后端，规避GStreamer兼容问题）
    int camId = 0;  // 固定使用 /dev/video0 (x86 OpenCV首个摄像头)
    if (!d->m_cap.open(camId, cv::CAP_V4L2)) {
        m_initOk.storeRelaxed(0);
        emit logMessage(QString("[摄像头] x86模拟模式：打开 /dev/video%1 失败，请检查设备是否存在且未被占用").arg(camId));
        emit cameraStatusChanged(false,
            QString("摄像头连接失败：无法打开 /dev/video%1").arg(camId));
        emit errorOccurred(QString("打开摄像头 /dev/video%1 失败，请检查设备连接和权限").arg(camId));
        return false;
    }
    d->m_cap.set(cv::CAP_PROP_FRAME_WIDTH, m_camWidth);
    d->m_cap.set(cv::CAP_PROP_FRAME_HEIGHT, m_camHeight);
    d->m_cap.set(cv::CAP_PROP_FPS, 30);
    m_consecutiveFailures = 0;  // [Fix M-10] initCamera成功时重置计数
#endif

    m_initOk.storeRelaxed(1);
    return true;
}

void CameraThread::releaseCamera() {
    m_initOk.storeRelaxed(0);

    auto* d = static_cast<CameraThreadPrivate*>(d_ptr);
    // [Fix M-11] 入口防护: 多次调用releaseCamera时跳过已释放的资源
    if (!d) return;

#ifndef MOCK_MODE  // [FIX] 原 __aarch64__ → 统一使用 MOCK_MODE 宏守卫
    if (d->m_camFd >= 0) {
        // 停止数据流
        enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        ioctl(d->m_camFd, VIDIOC_STREAMOFF, &type);

        // [Fix F-1] 动态vector: 解除所有mmap映射
        for (size_t i = 0; i < d->m_camVirtAddr.size(); i++) {
            if (d->m_camVirtAddr[i] && d->m_camVirtAddr[i] != MAP_FAILED) {
                munmap(d->m_camVirtAddr[i], d->m_camBuf[i].length);
                d->m_camVirtAddr[i] = nullptr;
            }
        }
        d->m_camVirtAddr.clear();
        d->m_camBuf.clear();

        close(d->m_camFd);
        d->m_camFd = -1;
    }

    // 释放RGB转换缓冲
    if (d->m_rgbBuffer) {
        free(d->m_rgbBuffer);
        d->m_rgbBuffer = nullptr;
    }
#else   // MOCK_MODE: OpenCV 资源释放
    if (d->m_cap.isOpened()) {
        d->m_cap.release();
    }
    // [Fix M-14] 释放x86复用RGB缓冲区
    if (d->m_x86RgbBuf) {
        free(d->m_x86RgbBuf);
        d->m_x86RgbBuf = nullptr;
        d->m_x86RgbBufSize = 0;
    }
#endif
}

// [Fix S-3] 补全重连逻辑：释放现有资源 → 重新初始化 → 返回实际执行结果
bool CameraThread::tryReconnect() {
    emit logMessage("[摄像头] 执行重连流程...");
    releaseCamera();
    // 短暂等待硬件稳定
    QThread::msleep(500);
    bool ok = initCamera();
    if (ok) {
        emit logMessage("[摄像头] 重连成功");
    } else {
        emit logMessage("[摄像头] 重连失败，稍后自动重试");
    }
    return ok;
}
