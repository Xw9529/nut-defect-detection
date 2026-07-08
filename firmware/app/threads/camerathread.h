#ifndef CAMERATHREAD_H
#define CAMERATHREAD_H

// =====================================================================
// camerathread.h — 摄像头采集线程（Layer 2 业务层，含 Q_OBJECT）
//
// 本文件含 Q_OBJECT，moc 会直接扫描。引入的 shared_buffer.h / data_structs.h
// 均为纯业务头（无 Q_OBJECT），依赖链不经过 UI 层，符合三层解耦架构。
// 成员仅保存裸指针，不实例化实体对象。
// =====================================================================

#include <QThread>
#include <QImage>
#include <QMutex>
#include <QWaitCondition>
#include <QAtomicInt>

// 完整引入业务模板/结构体头（实体成员需要完整类型定义）
#include "common/shared_buffer.h"
#include "common/data_structs.h"

class CameraThread : public QThread {
    Q_OBJECT
public:
    explicit CameraThread(QObject *parent = nullptr);
    ~CameraThread() override;
    void stop();
    bool isInitOk() const;
    bool getLatestFrame(QImage& frame);

    // 输出缓冲区（连接预处理线程）
    void setOutputBuffer(SharedBuffer<FramePackage>* buffer) {
        m_outputBuffer = buffer;
    }

signals:
    void frameCaptured(const QImage& frame);
    void errorOccurred(const QString& errorMsg);
    void logMessage(const QString& msg);
    void cameraStatusChanged(bool isConnected, const QString& msg);

protected:
    void run() override;

private:
    bool initCamera();
    void releaseCamera();
    bool tryReconnect();

    // 线程控制（QAtomicInt 替代 std::atomic<bool>，零 STL 依赖）
    QAtomicInt m_running{0};
    QAtomicInt m_initOk{0};
    QAtomicInt m_reconnecting{0};

    // 输出缓冲区（裸指针，不实例化实体对象）
    SharedBuffer<FramePackage>* m_outputBuffer = nullptr;

    // 帧缓存
    QImage m_latestFrame;
    QMutex m_frameMutex;
    QWaitCondition m_frameCond;
    QWaitCondition m_reconnectCond;  // [Fix M-2] 重连等待可中断唤醒
    QMutex m_reconnectMutex;         // [Fix M-2] 配合m_reconnectCond使用
    bool m_hasNewFrame = false;
    qint64 m_frameIdx = 0;

    // 配置参数
    int m_camWidth = 1280;
    int m_camHeight = 720;
    QString m_camDevice = "/dev/video21";
    int m_bufCount = 4;
    quint32 m_camPixelFormat = 0;  // [Fix M-4] 实际协商的V4L2像素格式（0=未协商）
    int m_consecutiveFailures = 0;   // [Fix M-10] x86读帧连续失败计数（替代static局部变量）

    // Pimpl: 硬件平台专属成员（V4L2/OpenCV），隔离 moc 对 <linux/videodev2.h> 的扫描
    void* d_ptr = nullptr;
};

#endif // CAMERATHREAD_H
