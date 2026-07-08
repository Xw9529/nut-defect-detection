#ifndef DATA_STRUCTS_H
#define DATA_STRUCTS_H

// =====================================================================
// data_structs.h — 缺陷检测系统全量数据结构定义（Layer 2 纯业务层）
//
// 本文件不含 Q_OBJECT，不触发 moc 扫描。
// 所有 Q_OBJECT 头文件禁止 #include 本文件，改用前置声明 + QByteArray。
// =====================================================================

#include <QImage>
#include <QRect>
#include <QString>
#include <QList>
#include <QMetaType>

// 纯枚举定义（零STL依赖，Q_OBJECT 头可安全引入）
#include "common/enum_types.h"

// C++ 标准库（仅 Layer 2 文件可自由使用）
#include <vector>
#include <string>
#include <chrono>
#include <cstdint>
#include <cstring>

// ==================== 全局缺陷等级判定阈值 ====================
// [Fault1-Fix] 等级判定: 置信度+面积双维度, AND逻辑, 避免OR导致面积达标即严重
//   SERIOUS: 置信度≥0.70 且 面积≥2500px² 且 面积≤8000px² (排除大面积背景)
//   NORMAL:  置信度≥0.35 且 面积≥900px²  (面积<2500或面积>8000但置信度够)
//   LIGHT:   置信度<0.35 或 面积<900      (自动过滤为轻微,不触发告警)
// [FaultFix-P0-2] 消除YOLO阈值与等级阈值的"无人区"
//   YOLO stain=0.40 < 旧NORMAL=0.45 → conf∈[0.40,0.45)缺陷被检出但判为LIGHT → 舵机不动作
//   修复: NORMAL降至0.35, 低于最低YOLO分类别阈值(stain=0.40), 确保YOLO检出即至少NORMAL
//   面积保护(900px²)仍然生效: 极小噪声框即使高置信度也判为LIGHT
#define DEFECT_LEVEL_SERIOUS_CONF  0.70f   /* 严重缺陷: 置信度阈值 (0.80→0.70,缓解过于严格) */
#define DEFECT_LEVEL_SERIOUS_AREA  2500    /* 严重缺陷: 框面积下限(px²) */
#define DEFECT_LEVEL_SERIOUS_AREA_MAX 8000 /* 严重缺陷: 框面积上限(px²) 超过→背景误检降级 */
#define DEFECT_LEVEL_NORMAL_CONF   0.35f   /* [FaultFix-P0-2] 一般缺陷: 0.45→0.35, 低于YOLO最低阈值0.40 */
#define DEFECT_LEVEL_NORMAL_AREA    900    /* 一般缺陷: 框面积下限(px²) — 保持不变 */
#define DEFECT_LEVEL_LIGHT_CONF    0.35f   /* [FaultFix-P0-2] 与NORMAL_CONF同步, 低于此值且area<900→LIGHT */

// [Fix I-04] 统一默认模型路径宏：所有读取 Model/Path 配置的模块均引用此宏，
//   消除 main.cpp 与 uivideowidget.cpp 两处默认值不一致导致的模型加载失败风险。
#define DEFAULT_MODEL_PATH  "model/best_final_int8.rknn"

// [L-1 Fix] Letterbox灰度填充值统一定义宏，替代各处分散的 GRAY_VALUE=114 硬编码
//   YOLO标准填充值，所有letterbox预处理和NPU输入buffer初始化统一使用此值
#define LETTERBOX_GRAY_VALUE  114

// [Batch-3 优化] 全局工程常量统一定义（消除跨文件硬编码）
#define NPU_INPUT_ALIGN_SIZE   4096   /* NPU输入张量内存对齐字节数(RK3588页大小) */
#define DEFAULT_INFER_TIMEOUT_MS  500 /* 推理超时默认值(ms), 配置文件可覆盖 */
#define MAX_FRAME_AGE_MS          200 /* 帧最大有效期(ms), 超过则丢弃 */
#define RGA_CONSECUTIVE_FAIL_MAX    5 /* RGA连续失败阈值, 达到后切换纯CPU模式 */
#define SERIAL_FRAME_TIMEOUT_MS   500 /* 串口帧边界超时(ms) */
#define SERIAL_RX_TIMEOUT_MS      200 /* MCU端接收字节超时(ms) */
#define SERIAL_CS_FAIL_MAX          3 /* 串口CS校验连续失败上限 */

// [Batch-3 优化] 统一日志宏: 消除 printf/qDebug 混用, 统一对接Qt日志 + 模块标签
//   使用: LOG_I("[CAM]", "init OK %dx%d", w, h);
//         LOG_E("[NPU]", "rknn_run timeout %dms", ms);
// Audit Fix: [L-1] 系统中同时存在三套日志宏族:
//   - LOG_D/I/W/E/F (data_structs.h, 推荐) — Qt日志+模块标签
//   - ENGINE_LOG/ENGINE_WARN/ENGINE_ERROR (debug_utils.h) — printf封装
//   - DBG_LOG0 (debug_utils.h) — 帧级白盒验证日志
//   建议逐步迁移到LOG_*族, 但当前混用不影响功能.
#include <QDebug>
#define LOG_D(tag, fmt, ...) qDebug()    << tag << QString::asprintf(fmt, ##__VA_ARGS__)
#define LOG_I(tag, fmt, ...) qInfo()     << tag << QString::asprintf(fmt, ##__VA_ARGS__)
#define LOG_W(tag, fmt, ...) qWarning()  << tag << QString::asprintf(fmt, ##__VA_ARGS__)
#define LOG_E(tag, fmt, ...) qCritical() << tag << QString::asprintf(fmt, ##__VA_ARGS__)
// 致命错误: 同时写stderr + Qt日志, 确保crash前信息不丢失
#define LOG_F(tag, fmt, ...) do { \
    fprintf(stderr, "[FATAL]%s " fmt "\n", tag, ##__VA_ARGS__); \
    qCritical() << tag << QString::asprintf(fmt, ##__VA_ARGS__); \
} while(0)

// ==================== 基础结构体 ====================

// ROI感兴趣区域配置
struct ROIConfig {
    bool enable = false;
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;

    bool isValid() const {
        return enable && width > 0 && height > 0;
    }
};

// 推理引擎原始输出结果
struct DetectResult {
    int class_id;
    float confidence;
    int x1;
    int y1;
    int x2;
    int y2;
    std::string class_name;
};

// UI层检测框结构体
struct DetectionBox {
    int class_id;
    float confidence;
    QRect box;
    QString className;
    DefectLevel level;
    int track_id = -1;    // 跟踪ID
};
Q_DECLARE_METATYPE(DetectionBox)
Q_DECLARE_METATYPE(QList<DetectionBox>)

// 流水线帧数据包（线程间传递）
struct FramePackage {
    QImage image;                // 原图（UI显示用，QImage隐式共享+引用计数）
    qint64 timestamp;            // 采集时间戳
    int frame_id = 0;            // 帧序号
    int buf_index = 0;           // DMA缓冲区索引（ARM用）
    bool is_valid = false;       // 数据有效性

    // 预处理输出（ARM平台NPU输入，x86为nullptr不分配）
    uint8_t* preprocess_data = nullptr;
    int preprocess_size = 0;

    // 推理原始输出（后处理用）
    std::vector<float> raw_output;

    // 最终检测结果
    QList<DetectionBox> results;

    // 流水线拆分：推理线程直接存入引擎原始输出，后处理线程转换为DetectionBox
    std::vector<DetectResult> raw_detections;  // 引擎原始检测结果（未转换）

    // 推理原始输出张量（推理线程→后处理线程传递，深拷贝保证内存独立）
    std::vector<uint8_t> raw_tensors;  // RKNN输出张量完整深拷贝
    int    raw_tensor_count = 0;       // 输出张量数量
    int    cam_w = 1280, cam_h = 720;  // 相机分辨率（坐标映射用）
    float  letterbox_scale = 1.0f;     // Letterbox缩放比（坐标映射用）
    int    letterbox_pad_x = 0;        // Letterbox X偏移
    int    letterbox_pad_y = 0;        // Letterbox Y偏移
    bool   letterbox_params_valid = false;  // [H-1 Fix] PreprocessThread已写入letterbox参数标志
    bool   raw_valid = false;           // 原始张量数据是否有效

    // 拷贝安全：补全全部字段深拷贝，修复异步后处理管线数据丢失问题
    FramePackage() = default;

    // 拷贝构造：深拷贝 preprocess_data + 全部推理/坐标映射字段
    FramePackage(const FramePackage& other)
        : image(other.image)
        , timestamp(other.timestamp)
        , frame_id(other.frame_id)
        , buf_index(other.buf_index)
        , is_valid(other.is_valid)
        , preprocess_data(nullptr)
        , preprocess_size(other.preprocess_size)
        , raw_output(other.raw_output)
        , results(other.results)
        , raw_detections(other.raw_detections)
        , raw_tensors(other.raw_tensors)
        , raw_tensor_count(other.raw_tensor_count)
        , cam_w(other.cam_w)
        , cam_h(other.cam_h)
        , letterbox_scale(other.letterbox_scale)
        , letterbox_pad_x(other.letterbox_pad_x)
        , letterbox_pad_y(other.letterbox_pad_y)
        , letterbox_params_valid(other.letterbox_params_valid)
        , raw_valid(other.raw_valid)
    {
        if (other.preprocess_data && other.preprocess_size > 0) {
            // [Fix M-4] 使用aligned_alloc确保NPU DMA 4096字节页对齐
            size_t alignedSize = ((other.preprocess_size + NPU_INPUT_ALIGN_SIZE - 1)
                                  / NPU_INPUT_ALIGN_SIZE) * NPU_INPUT_ALIGN_SIZE;
            preprocess_data = (uint8_t*)aligned_alloc(NPU_INPUT_ALIGN_SIZE, alignedSize);
            if (preprocess_data) {
                memcpy(preprocess_data, other.preprocess_data, other.preprocess_size);
            } else {
                fprintf(stderr, "[FATAL] FramePackage copy: aligned_alloc preprocess_data failed, "
                        "size=%d, frame_id=%d\n",
                        other.preprocess_size, other.frame_id);
                preprocess_size = 0;
            }
        }
    }

    // 拷贝赋值：补全全部字段深拷贝
    FramePackage& operator=(const FramePackage& other) {
        if (this != &other) {
            if (preprocess_data) { free(preprocess_data); preprocess_data = nullptr; }
            image             = other.image;
            timestamp         = other.timestamp;
            frame_id          = other.frame_id;
            buf_index         = other.buf_index;
            is_valid          = other.is_valid;
            raw_output        = other.raw_output;
            results           = other.results;
            raw_detections    = other.raw_detections;
            raw_tensors       = other.raw_tensors;
            raw_tensor_count  = other.raw_tensor_count;
            cam_w             = other.cam_w;
            cam_h             = other.cam_h;
            letterbox_scale   = other.letterbox_scale;
            letterbox_pad_x   = other.letterbox_pad_x;
            letterbox_pad_y   = other.letterbox_pad_y;
            letterbox_params_valid = other.letterbox_params_valid;
            raw_valid         = other.raw_valid;
            // [Fix M-4] 使用aligned_alloc确保NPU DMA 4096字节页对齐
            if (other.preprocess_data && other.preprocess_size > 0) {
                size_t alignedSize = ((other.preprocess_size + NPU_INPUT_ALIGN_SIZE - 1)
                                      / NPU_INPUT_ALIGN_SIZE) * NPU_INPUT_ALIGN_SIZE;
                preprocess_data = (uint8_t*)aligned_alloc(NPU_INPUT_ALIGN_SIZE, alignedSize);
                if (preprocess_data) {
                    memcpy(preprocess_data, other.preprocess_data, other.preprocess_size);
                    preprocess_size = other.preprocess_size;
                } else {
                    preprocess_size = 0;
                }
            } else {
                preprocess_size = 0;
            }
        }
        return *this;
    }

    // [Fix I-01] 移动构造：转移 preprocess_data 内存所有权，源对象指针置空
    //   编译器隐式生成的移动构造仅做浅拷贝，源对象析构时 free 同一块内存，
    //   队列中的元素持有悬空指针 → ARM64 真机 Use-After-Free。
    FramePackage(FramePackage&& other) noexcept
        : image(std::move(other.image))
        , timestamp(other.timestamp)
        , frame_id(other.frame_id)
        , buf_index(other.buf_index)
        , is_valid(other.is_valid)
        , preprocess_data(other.preprocess_data)
        , preprocess_size(other.preprocess_size)
        , raw_output(std::move(other.raw_output))
        , results(std::move(other.results))
        , raw_detections(std::move(other.raw_detections))
        , raw_tensors(std::move(other.raw_tensors))
        , raw_tensor_count(other.raw_tensor_count)
        , cam_w(other.cam_w)
        , cam_h(other.cam_h)
        , letterbox_scale(other.letterbox_scale)
        , letterbox_pad_x(other.letterbox_pad_x)
        , letterbox_pad_y(other.letterbox_pad_y)
        , letterbox_params_valid(other.letterbox_params_valid)
        , raw_valid(other.raw_valid)
    {
        // 剥夺源对象所有权，确保 ~FramePackage() 不重复释放
        other.preprocess_data = nullptr;
        other.preprocess_size = 0;
    }

    // [Fix I-01] 移动赋值：先释放自身 preprocess_data，再转移源对象所有权
    FramePackage& operator=(FramePackage&& other) noexcept {
        if (this != &other) {
            if (preprocess_data) { free(preprocess_data); }
            image             = std::move(other.image);
            timestamp         = other.timestamp;
            frame_id          = other.frame_id;
            buf_index         = other.buf_index;
            is_valid          = other.is_valid;
            preprocess_data   = other.preprocess_data;
            preprocess_size   = other.preprocess_size;
            raw_output        = std::move(other.raw_output);
            results           = std::move(other.results);
            raw_detections    = std::move(other.raw_detections);
            raw_tensors       = std::move(other.raw_tensors);
            raw_tensor_count  = other.raw_tensor_count;
            cam_w             = other.cam_w;
            cam_h             = other.cam_h;
            letterbox_scale   = other.letterbox_scale;
            letterbox_pad_x   = other.letterbox_pad_x;
            letterbox_pad_y   = other.letterbox_pad_y;
            letterbox_params_valid = other.letterbox_params_valid;
            raw_valid         = other.raw_valid;
            // 剥夺源对象所有权，确保不重复释放
            other.preprocess_data = nullptr;
            other.preprocess_size = 0;
        }
        return *this;
    }

    ~FramePackage() {
        if (preprocess_data) {
            free(preprocess_data);
            preprocess_data = nullptr;
        }
    }
};
Q_DECLARE_METATYPE(FramePackage)

// 跨线程QueuedConnection传递的自定义类型元类型声明
Q_DECLARE_METATYPE(ROIConfig)

// 缺陷记录（数据库存储）
struct DefectRecord {
    QString timestamp;
    QString className;
    float confidence;
    int x, y, w, h;
    QString imagePath;
    DefectLevel level;
    int track_id;
};
Q_DECLARE_METATYPE(DefectRecord)

// 性能统计数据 — 补全真实运行指标字段
struct PerformanceStats {
    float capture_fps = 0;
    float infer_fps = 0;
    float preprocess_ms = 0;
    float infer_ms = 0;
    float postprocess_ms = 0;
    float total_latency_ms = 0;
    float cpu_temp = 0;
    float npu_temp = 0;
    float success_rate = 100.0f;       // 推理成功率 (%)
    int   defect_count_today = 0;      // 当日累计缺陷数
    int   alarm_count = 0;             // 累计告警次数（严重）
    int   normal_count = 0;            /* 竞赛优化：一般缺陷计数 */
    int   light_count = 0;             /* 竞赛优化：轻微缺陷计数 */
    float cpu_usage = 0;               /* 竞赛优化：CPU占用率(%) */
    float npu_usage = 0;               /* 竞赛优化：NPU占用率(%) */
    float adaptive_threshold = 0.45f;  /* 竞赛优化：自适应光照后的当前有效阈值 */
    int   total_processed = 0;         /* 竞赛优化：累计处理工件数 */
    int   runtime_seconds = 0;         /* 竞赛优化：系统运行时长(秒) */
    float base_threshold = 0.45f;      /* 国赛优化：基础阈值(来自配置文件) */
    float applied_bias = 0.0f;         /* 国赛优化：实际生效的光照偏置(±0.15) */
    ScheduleMode current_mode;
};
Q_DECLARE_METATYPE(PerformanceStats)

#endif // DATA_STRUCTS_H
