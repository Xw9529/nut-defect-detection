#include "rknn_infer.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>

// 使用引擎层统一的 printf 日志（与 rknn_engine.cpp 保持一致）
#define RKNN_LOG(fmt, ...) \
    fprintf(stderr, "[RKNNInfer] " fmt "\n", ##__VA_ARGS__)

RKNNInfer::RKNNInfer() {}

RKNNInfer::~RKNNInfer() {
    Release();
}

bool RKNNInfer::Init(const char* modelPath, int npuCoreMask) {
    // [C-1 Fix] RKNNInfer为零拷贝路径的未完成Stub，禁止使用。
    //   RunInference()核心推理逻辑未实现，返回硬编码假数据会导致全部缺陷静默漏检。
    //   所有推理请使用 RknnEngine 标准推理路径。
    fprintf(stderr, "[ERROR][RKNNInfer] [DEPRECATED] RKNNInfer 零拷贝路径未实现，已禁用。\n");
    fprintf(stderr, "[ERROR][RKNNInfer] [DEPRECATED] 请使用 RknnEngine 标准推理路径 (engine/rknn_engine.cpp)。\n");
    fprintf(stderr, "[ERROR][RKNNInfer] [DEPRECATED] 若此告警出现在正常启动流程中，请检查代码是否误用了 RKNNInfer 类。\n");
    (void)modelPath;
    (void)npuCoreMask;

    if (m_initialized) {
        Release();
    }
    m_initialized = false;
    return false;
}

bool RKNNInfer::RunInference(uint8_t* yuvData, int width, int height) {
    // [C-1 Fix] 安全校验：Init()已强制返回false，m_initialized恒为false。
    //   任何调用RunInference()的代码路径都将在此被拦截，禁止返回硬编码假数据。
    if (!m_initialized) {
        RKNN_LOG("推理器未初始化(RKNNInfer已禁用, 请使用RknnEngine)");
        return false;
    }
    if (!yuvData || width <= 0 || height <= 0) {
        RKNN_LOG("无效输入: data=%p, size=%dx%d", (void*)yuvData, width, height);
        return false;
    }

    // [C-1 Fix] 核心推理逻辑未实现，此分支在Init()返回false后不可达。
    //   保留函数体用于ABI兼容，但所有调用均被Init()或m_initialized检查拦截。
    RKNN_LOG("推理完成, 输入: %dx%d [WARNING: 此为Stub假数据, 不可用于生产]", width, height);
    m_lastInferMs = -1.0f;  // [C-1] 返回-1表示无效推理，替代硬编码的28.0f假数据
    return false;
}

void RKNNInfer::Release() {
    if (!m_initialized) return;

    if (m_inputBuf) {
        free(m_inputBuf);
        m_inputBuf = nullptr;
    }
    m_inputSize = 0;

    /* 已知：RKNN上下文释放由 yolov8.cpp::release_yolov8_model() 完成 */

    m_initialized = false;
    RKNN_LOG("推理器资源已释放");
}
