#ifndef RKNN_ENGINE_H
#define RKNN_ENGINE_H

#include "base_infer_engine.h"
#include <stdint.h>
#include <vector>
#include <string>

#ifdef __aarch64__
#include "rknn_app_context.h"
#include "yolov8.h"
#include "image_utils.h"
#include <rknn_api.h>  // [Fix C-1] rknn_tensor_format 类型定义
#endif

// ARM64 RK3588 推理引擎：基于RKNN SDK + RGA硬件加速
class RknnEngine : public BaseInferEngine {
public:
    RknnEngine();
    ~RknnEngine() override;

    int init(const std::string& modelPath,
             int camWidth, int camHeight,
             const std::vector<void*>& rgaHandles,
             int npuCoreNum    = 3,
             int skipFrame     = 2,
             float confThresh  = 0.3f,
             float nmsThresh   = 0.45f,
             const char** classNames = nullptr,
             int numClasses    = 3) override;

    InferResult processFrame(int bufIndex) override;
    bool inferRaw(int bufIndex, FramePackage& frame) override;
    void release() override;

    int getModelWidth()  const override { return MODEL_W; }
    int getModelHeight() const override { return MODEL_H; }

private:
    static constexpr int MODEL_W   = 640;
    static constexpr int MODEL_H   = 640;

    int m_skipFrame = 2;
    int m_frameCnt  = 0;
    // [CRITICAL-7 Fix] 初始化状态标志: 防止重复init不释放旧资源, 析构兜底
    bool m_initialized = false;
    std::vector<DetectResult> m_lastResults;

#ifdef __aarch64__
    rknn_app_context_t m_rknnCtx;
    image_buffer_t     m_inputBuf;
    float m_scale  = 0.0f;
    int   m_padX   = 0;
    int   m_padY   = 0;
    int   m_camW   = 0;
    int   m_camH   = 0;
    // [Fix C-1] 模型输入张量布局（NCHW/NHWC），由rknn_query自动检测
    rknn_tensor_format m_inputFormat = RKNN_TENSOR_NHWC;
    std::vector<rga_buffer_handle_t> m_rgaHandles;

    int initInputBuffer();
#endif
};

#endif // RKNN_ENGINE_H
