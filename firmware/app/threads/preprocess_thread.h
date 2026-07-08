#ifndef PREPROCESS_THREAD_H
#define PREPROCESS_THREAD_H

// =====================================================================
// preprocess_thread.h — 预处理线程（Layer 2 业务层，含 Q_OBJECT）
//
// 本文件含内部实体对象 SharedBuffer<FramePackage> internal_output_buffer_，
// 必须完整引入 shared_buffer.h 和 data_structs.h 提供完整类型定义，
// 否则编译器报 incomplete type 错误。
// =====================================================================

#include <QThread>
#include <QByteArray>
#include <QAtomicInt>

// 完整引入业务模板/结构体头（实体成员需要完整类型定义）
#include "common/shared_buffer.h"
#include "common/data_structs.h"

// 预处理线程：RGA硬件加速 + Letterbox缩放 + ROI裁剪
class PreprocessThread : public QThread {
    Q_OBJECT
public:
    explicit PreprocessThread(QObject *parent = nullptr);
    ~PreprocessThread() override;

    void stop();

    // 设置输入缓冲区（连接采集线程输出）
    void setInputBuffer(SharedBuffer<FramePackage>* inputBuffer);

    // 设置输出缓冲区（外部提供时覆盖内部缓冲）
    void setOutputBuffer(SharedBuffer<FramePackage>* buffer) {
        if (buffer) {
            external_output_buffer_ = buffer;
            output_buffer_ = buffer;
        }
    }

    // 获取输出缓冲区（连接推理线程输入）
    SharedBuffer<FramePackage>* getOutputBuffer() { return output_buffer_; }

    // 设置ROI配置（接收序列化字节流，反序列化在 .cpp 内完成）
    void setROIConfig(const QByteArray& roiData);

    // 设置模型输入尺寸
    void setModelInputSize(int width, int height);

signals:
    void errorOccurred(const QString& errorMsg);
    void logMessage(const QString& msg);
    void preprocessTimeUpdated(float ms);

protected:
    void run() override;

private:
    bool processFrame(FramePackage& frame);
    bool rgaPreprocess(FramePackage& frame);
    bool cpuPreprocess(FramePackage& frame);

    // QAtomicInt 替代 std::atomic<bool>，零 STL 依赖
    QAtomicInt running_{0};

    SharedBuffer<FramePackage>* input_buffer_ = nullptr;
    SharedBuffer<FramePackage>* external_output_buffer_ = nullptr;
    SharedBuffer<FramePackage>* output_buffer_ = &internal_output_buffer_;
    // 内部实体对象 — 需要 SharedBuffer<FramePackage> 完整类型定义
    SharedBuffer<FramePackage> internal_output_buffer_;

    // ROI 配置字段（展平存储，避免在头文件引入 ROIConfig 完整定义）
    bool roi_enable_ = false;
    int roi_x_ = 0, roi_y_ = 0, roi_w_ = 0, roi_h_ = 0;

    int model_width_ = 640;
    int model_height_ = 640;
    bool rga_available_ = false;
};

#endif // PREPROCESS_THREAD_H
