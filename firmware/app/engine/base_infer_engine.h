#ifndef BASE_INFER_ENGINE_H
#define BASE_INFER_ENGINE_H

#include <string>
#include <vector>
#include <cstdint>
#include "common/data_structs.h"

// 推理结果结构体（各引擎实现通用）
struct InferResult {
    std::vector<DetectResult> detections;
    float preprocess_ms  = 0.0f;
    float infer_ms       = 0.0f;
    float postprocess_ms = 0.0f;
    bool  success        = true;     // 本次推理是否成功
    int   error_code     = 0;        // 失败时错误码
};

// 推理引擎抽象基类（统一 Mock / RKNN 接口）
class BaseInferEngine {
public:
    virtual ~BaseInferEngine() = default;

    // 初始化引擎（模型路径、相机参数、NPU/阈值等）
    virtual int init(const std::string& modelPath,
                     int camWidth, int camHeight,
                     const std::vector<void*>& rgaHandles,
                     int npuCoreNum    = 3,
                     int skipFrame     = 2,
                     float confThresh  = 0.3f,
                     float nmsThresh   = 0.45f,
                     const char** classNames = nullptr,
                     int numClasses    = 3) = 0;

    // 处理单帧（bufIndex：ARM DMA缓冲索引，x86忽略）
    virtual InferResult processFrame(int bufIndex) = 0;

    // 推理+后处理流水线拆分：仅执行NPU推理，原始张量存入frame.raw_tensors
    // 后处理线程后续调用 decodeRawTensors() 完成CPU解码
    virtual bool inferRaw(int bufIndex, FramePackage& frame) = 0;

    // 释放所有资源
    virtual void release() = 0;

    // 模型输入尺寸
    virtual int getModelWidth()  const = 0;
    virtual int getModelHeight() const = 0;
};

#endif // BASE_INFER_ENGINE_H
