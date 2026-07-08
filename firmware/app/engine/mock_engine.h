#ifndef MOCK_ENGINE_H
#define MOCK_ENGINE_H

#include "base_infer_engine.h"
#include <vector>
#include <string>

// x86模拟推理引擎：生成Mock检测框用于开发调试
class MockEngine : public BaseInferEngine {
public:
    MockEngine();
    ~MockEngine() override;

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
    static constexpr int MODEL_W = 640;
    static constexpr int MODEL_H = 640;

    int  m_mockFrameCnt = 0;
    int  m_skipFrame    = 2;
    std::vector<DetectResult> m_lastResults;
};

// 模拟缺陷生成（x86专用）
void generateMockDefects(std::vector<DetectResult>& dets, int frameIdx,
                         int imgW, int imgH);

// [Mock模式兼容] 分类别置信度阈值设置 — 原定义在 yolov8.cpp，Mock 模式提供空实现
// 签名与 yolov8.h 完全一致，保证 Mock 模式下 uivideowidget / detectionthread 编译通过
void init_per_class_thresholds(float scratch, float chip, float stain);

#endif // MOCK_ENGINE_H
