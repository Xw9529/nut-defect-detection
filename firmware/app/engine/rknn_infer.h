#ifndef RKNN_INFER_H
#define RKNN_INFER_H

#include <cstdint>
#include <string>

// 精简版RKNN推理器（零拷贝路径，直接绑定RGA输出内存）
// 与 RknnEngine 互补：RknnEngine 做完整pipeline（letterbox+NMS+坐标映射），
// 本类仅做单帧快速推理，适用于已知预处理已完成的场景。
//
// [C-1 Fix] 此类为零拷贝路径的未完成Stub实现，RunInference()核心逻辑未实现，
//   返回硬编码假数据。已标记为deprecated，编译期告警禁止误用。
//   所有推理请使用 RknnEngine 标准路径。
class [[deprecated("Use RknnEngine instead — RKNNInfer zero-copy path is not implemented")]] RKNNInfer {
public:
    RKNNInfer();
    ~RKNNInfer();

    // 初始化：加载模型 + 配置NPU核心
    bool Init(const char* modelPath, int npuCoreMask = 3);

    // 执行推理：输入YUV数据，输出检测框列表
    // 返回 true 表示推理成功
    bool RunInference(uint8_t* yuvData, int width, int height);

    // 释放资源
    void Release();

    // 获取最后推理耗时(ms)
    float GetLastInferTimeMs() const { return m_lastInferMs; }

private:
    void* m_rknnCtx = nullptr;      // RKNN上下文句柄
    uint8_t* m_inputBuf = nullptr;  // 输入buffer（DMA或堆）
    int m_inputSize = 0;
    float m_lastInferMs = 0.0f;
    bool m_initialized = false;
};

#endif // RKNN_INFER_H
