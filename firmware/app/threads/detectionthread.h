#ifndef DETECTION_THREAD_H
#define DETECTION_THREAD_H

// =====================================================================
// detectionthread.h — 推理线程（Layer 2 业务层，含 Q_OBJECT）
//
// 本文件含内部实体对象 SharedBuffer<FramePackage> internalBuf_{2}，
// 必须完整引入 shared_buffer.h 和 data_structs.h 提供完整类型定义，
// 否则编译器报 incomplete type 错误。
// =====================================================================

#include <QThread>
#include <QString>
#include <QAtomicInt>

// 完整引入业务模板/结构体/引擎头（实体成员需要完整类型定义）
#include "common/shared_buffer.h"
#include "common/data_structs.h"
#include "engine/base_infer_engine.h"

// 推理线程：持有引擎抽象指针，平台切换无需修改本类
class DetectionThread : public QThread {
    Q_OBJECT
public:
    explicit DetectionThread(const QString& modelPath, QObject *parent = nullptr);
    ~DetectionThread() override;

    void stop();

    // 管道缓冲区接口
    void setInputBuffer(SharedBuffer<FramePackage>* buf);
    void setOutputBuffer(SharedBuffer<FramePackage>* buf);
    SharedBuffer<FramePackage>* getOutputBuffer() { return outputBuffer_; }

    // 推理参数
    void setNpuCoreNum(int n);
    void setSkipFrame(int n);

signals:
    void modelStatusChanged(bool loaded, const QString& msg);
    void errorOccurred(const QString& msg);
    void logMessage(const QString& msg);
    void inferTimeUpdated(float preMs, float infMs, float postMs);

protected:
    void run() override;

private:
    // 平台工厂：根据编译宏创建对应引擎实例
    static BaseInferEngine* createEngine(const QString& modelPath);

    QString  modelPath_;
    BaseInferEngine* engine_ = nullptr;

    // QAtomicInt 替代 std::atomic<bool>，零 STL 依赖
    QAtomicInt running_{0};
    SharedBuffer<FramePackage>* inputBuffer_  = nullptr;
    SharedBuffer<FramePackage>* extOutBuffer_ = nullptr;
    SharedBuffer<FramePackage>* outputBuffer_ = &internalBuf_;
    // 内部实体对象 — 需要 SharedBuffer<FramePackage> 完整类型定义
    SharedBuffer<FramePackage>  internalBuf_{2};

    int npuCoreNum_ = 3;
    int skipFrame_  = 1;
    int frameCount_ = 0;
};

#endif // DETECTION_THREAD_H
