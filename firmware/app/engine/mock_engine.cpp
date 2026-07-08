#include "mock_engine.h"
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <thread>
#include <chrono>

// ========== 模拟缺陷生成器 ==========
void generateMockDefects(std::vector<DetectResult>& dets, int /*frameIdx*/,
                         int imgW, int imgH) {
    dets.clear();
    static const char* classNames[] = {"scratch", "chip", "stain"};

    for (int i = 0; i < 4; i++) {
        DetectResult dr;
        dr.class_id = i % 3;
        dr.class_name = classNames[dr.class_id];

        int boxW = 60 + rand() % 91;
        int boxH = 60 + rand() % 91;
        dr.x1 = 20 + rand() % (imgW - boxW - 20);
        dr.y1 = 20 + rand() % (imgH - boxH - 20);
        dr.x2 = dr.x1 + boxW;
        dr.y2 = dr.y1 + boxH;
        dr.confidence = 0.50f + (rand() % 41) / 100.0f;

        dets.push_back(dr);
    }
}

// ========== MockEngine ==========
MockEngine::MockEngine()  = default;
MockEngine::~MockEngine() { release(); }

int MockEngine::init(const std::string& modelPath,
                     int camWidth, int camHeight,
                     const std::vector<void*>& rgaHandles,
                     int npuCoreNum, int skipFrame,
                     float confThresh, float nmsThresh,
                     const char** classNames, int numClasses)
{
    (void)camWidth; (void)camHeight;
    (void)rgaHandles; (void)classNames;
    m_skipFrame = skipFrame;
    m_mockFrameCnt = 0;
    m_lastResults.clear();
    srand((unsigned)time(nullptr) ^ 0xA5A5);

    printf("[MockEngine] 初始化成功\n");
    printf("  模型: %s  NPU(模拟): %d  跳帧: %d  置信度阈值: %.2f  NMS: %.2f  类别数: %d\n",
           modelPath.c_str(), npuCoreNum, skipFrame, confThresh, nmsThresh, numClasses);
    return 0;
}

InferResult MockEngine::processFrame(int bufIndex) {
    (void)bufIndex;
    m_mockFrameCnt++;

    InferResult result;
    result.detections = m_lastResults;

    // 模拟推理耗时
    std::this_thread::sleep_for(std::chrono::milliseconds(15));

    result.preprocess_ms  = 1.2f;
    result.infer_ms       = 28.0f;
    result.postprocess_ms = 0.8f;

    // 跳帧处理
    if (m_mockFrameCnt % m_skipFrame != 0) {
        return result;
    }

    // 生成模拟框
    std::vector<DetectResult> mockDets;
    generateMockDefects(mockDets, m_mockFrameCnt / m_skipFrame, 640, 640);

    printf("[MockEngine] 帧%u 生成 %zu 个检测框\n", m_mockFrameCnt, mockDets.size());
    for (size_t i = 0; i < mockDets.size(); i++) {
        printf("  [%zu] %s conf=%.3f (%d,%d)-(%d,%d)\n",
               i, mockDets[i].class_name.c_str(), mockDets[i].confidence,
               mockDets[i].x1, mockDets[i].y1, mockDets[i].x2, mockDets[i].y2);
    }

    m_lastResults = mockDets;
    result.detections = mockDets;
    return result;
}

// 流水线拆分：返回原始DetectResult，不做DetectionBox转换（由Postprocess线程完成）
/* 修复P1-3：设置frame.raw_valid = true，与RknnEngine::inferRaw(line 461)行为一致。
 *   旧实现遗漏此标志，导致Mock模式下PostprocessThread跳过raw_detections→DetectionBox转换。 */
bool MockEngine::inferRaw(int bufIndex, FramePackage& frame) {
    InferResult r = processFrame(bufIndex);
    frame.raw_detections = r.detections;  // 存入原始结果
    frame.raw_valid = true;               /* 修复P1-3：标记原始检测结果有效 */
    frame.letterbox_scale = 1.0f;
    frame.letterbox_pad_x = 0;
    frame.letterbox_pad_y = 0;
    // [Fix I-09] 补齐cam_w/cam_h，与RknnEngine::inferRaw保持一致
    frame.cam_w = MODEL_W;
    frame.cam_h = MODEL_H;
    return r.success;
}

void MockEngine::release() {
    m_mockFrameCnt = 0;
    m_lastResults.clear();
    printf("[MockEngine] 资源已释放\n");
}

// ========== Mock模式兼容: init_per_class_thresholds ==========
// [Mock模式兼容] 原定义在 yolov8.cpp，Mock模式下该文件不编译。
// 此处提供空实现，保证 uivideowidget / detectionthread 调用链接通过。
void init_per_class_thresholds(float scratch, float chip, float stain) {
    (void)scratch; (void)chip; (void)stain;
    printf("[MockEngine] 分类阈值设置 — scratch:%.2f chip:%.2f stain:%.2f (Mock 空实现)\n",
           scratch, chip, stain);
}
