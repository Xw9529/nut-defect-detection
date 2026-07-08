#include "yolov8.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <algorithm>
#include <QDebug>
#include "common/debug_utils.h"  // [BuildFix] ENGINE_ERROR/ENGINE_LOG/ENGINE_WARN 统一日志宏
#include "utils/config_manager.h"  // [Fix R2] validate_rknn_model_classes内部读取归一化配置
#include <thread>         // [CRITICAL-2] std::thread异步封装rknn_run
#include <chrono>         // [CRITICAL-2] std::chrono超时等待
#include <atomic>         // [CRITICAL-2] std::atomic跨线程标志位

// 全局后处理参数
static int g_num_classes = 3;
static float g_conf_thresholds[3] = {0.45f, 0.45f, 0.45f};  // [分级阈值] 按class_id索引：0=scratch 1=chip 2=stain
static float g_conf_threshold = 0.45f;  // 全局兜底阈值（兼容旧接口）
static float g_nms_threshold = 0.45f;
// [BugFix-3] 跨类NMS开关: true=跨类抑制(低置信度框被任何高置信度框抑制)
//   false=仅同类抑制(原行为, 保留不同类别共存可能)
static bool g_cross_class_nms = true;
static const char** g_class_names = nullptr;
static const int MAX_DETECT_NUM = 256;

// [P0-Fault1-Fix] 模型输入张量类型覆盖（默认UINT8，由RknnEngine::init()根据模型属性设置）
//   当模型实际期望FLOAT32/INT8而代码硬编码UINT8时，自动适配避免推理失效
// [Fix C-1] 模型输入张量类型覆盖（默认UINT8，由RknnEngine::init()根据模型属性设置）
//   当模型实际期望FLOAT32/INT8而代码硬编码UINT8时，自动适配避免推理失效
static rknn_tensor_type g_input_type_override = RKNN_TENSOR_UINT8;

// [Fix C-1] 模型输入张量布局（NCHW/NHWC），由RknnEngine::init()通过rknn_query读取模型实际布局设置
//   替代硬编码RKNN_TENSOR_NHWC，防止模型以NCHW导出时数据布局不匹配导致静默推理错误
static rknn_tensor_format g_input_fmt = RKNN_TENSOR_NHWC;  // 默认NHWC（相机数据天然HWC布局）
static bool g_input_fmt_overridden = false;  // 是否通过配置文件手动覆写

// [CRITICAL-2 Fix] NPU推理超时保护
//   原理: rknn_run是阻塞调用, NPU挂死时永不返回→推理线程永久阻塞→全系统冻结。
//   方案: 将rknn_run封装在std::thread异步线程中, 主线程wait_for超时后返回错误,
//        不销毁已挂死的异步线程(内核态ioctl阻塞), 而是标记NPU上下文"脏",
//        由上层RknnEngine::inferRaw()的连续超时计数器触发NPU上下文重置。
//   s_async_infer_ret / s_async_infer_done 为static变量,
//   超时后detach的线程仍可安全写入(static生命周期=进程级)。
static int                g_npu_infer_timeout_ms = 500;   // 超时阈值(ms), 由set_npu_infer_timeout_ms设置
static std::atomic<int>   s_npu_timeout_count{0};         // 累计超时次数(跨帧)
// [Fix C-1] NPU上下文"脏"标志: 当rknn_run超时且异步线程被detach后置true,
//   上层重试循环检测到此标志后必须跳过同ctx重试, 直接触发上下文重建。
static std::atomic<bool>  s_npu_ctx_stale{false};
// [Fix M-1] 模型输入尺寸(初始化时从RKNN tensor属性提取), 替代硬编码640.0f
static int s_model_w = 640;
static int s_model_h = 640;
static std::atomic<int>   s_async_infer_ret{-1};          // 异步线程写入的推理返回值
static std::atomic<bool>  s_async_infer_done{false};      // 异步线程完成标志

void set_npu_infer_timeout_ms(int timeout_ms) {
    if (timeout_ms < 100)  timeout_ms = 100;    // 下限100ms
    if (timeout_ms > 5000) timeout_ms = 5000;   // 上限5s
    g_npu_infer_timeout_ms = timeout_ms;
}

int get_npu_timeout_count() {
    return s_npu_timeout_count.load(std::memory_order_acquire);
}

void reset_npu_timeout_count() {
    s_npu_timeout_count.store(0, std::memory_order_release);
}

// [Fix C-1] NPU上下文stale标志: 超时detach后置true, 阻止同ctx重试
bool is_npu_ctx_stale() {
    return s_npu_ctx_stale.load(std::memory_order_acquire);
}
void clear_npu_ctx_stale() {
    s_npu_ctx_stale.store(false, std::memory_order_release);
}

// ============================================================
// 后处理模块初始化 / 资源释放
// ============================================================

void init_post_process(int num_classes, float conf_threshold, float nms_threshold, const char** class_names) {
    g_num_classes = num_classes;
    g_conf_threshold = conf_threshold;
    // 兼容模式：无分类别阈值时，三类统一使用全局值
    for (int i = 0; i < num_classes && i < 3; i++) {
        g_conf_thresholds[i] = conf_threshold;
    }
    g_nms_threshold = nms_threshold;
    g_class_names = class_names;
}

/* 修复P0-4：添加MOCK_MODE编译守卫，防止与mock_engine.cpp中的同名函数产生ODR重复符号链接错误 */
#ifndef MOCK_MODE
void init_per_class_thresholds(float scratch, float chip, float stain) {
    // [P0-Fault1-Fix] 阈值合法性校验：超出[0,1]范围自动降级为安全默认值，
    //   防止配置文件误写(如负数/大于1)导致全部检出被抑制或全部通过。
    //   安全默认值基于竞赛现场调优经验：划痕0.50(纹理干扰大)、崩边0.45(特征明显)、锈蚀0.40(需宽容)。
    auto validateThreshold = [](float val, const char* className, float safeDefault) -> float {
        if (val < 0.0f || val > 1.0f) {
            fprintf(stderr, "[WARN][YOLOv8] %s阈值=%.3f 超出[0,1]合法范围, "
                    "已自动降级为安全默认值%.2f, 请检查system_config.ini配置项\n",
                    className, val, safeDefault);
            return safeDefault;
        }
        if (val < 0.01f) {
            fprintf(stderr, "[WARN][YOLOv8] %s阈值=%.3f 过低(接近0), "
                    "可能导致大量误检, 建议不低于0.10\n",
                    className, val);
        }
        return val;
    };

    g_conf_thresholds[0] = validateThreshold(scratch, "Scratch(划痕)", 0.50f);
    g_conf_thresholds[1] = validateThreshold(chip,    "Chip(崩边)",   0.45f);
    g_conf_thresholds[2] = validateThreshold(stain,   "Stain(锈蚀)",  0.45f);  // [DetFix] 0.40→0.45 与chip对齐, 抑制空白帧噪声

    // [P0-Fault1-Fix] 诊断日志：记录当前生效的分类别阈值，便于现场排障
    qDebug() << "[YOLOv8] 分类别置信度阈值已更新:"
             << "Scratch(划痕)=" << g_conf_thresholds[0]
             << "Chip(崩边)="   << g_conf_thresholds[1]
             << "Stain(锈蚀)="  << g_conf_thresholds[2]
             << "| 来源: 配置文件system_config.ini → ConfThresholdScratch/Chip/Stain";

    // [BugFix-2] 噪声地板告警: 3分类YOLO在无目标时sigmoid(0)=0.5,
    //   任何阈值≤0.50都会让无目标网格通过, 产生大量假阳性
    for (int i = 0; i < 3; i++) {
        if (g_conf_thresholds[i] <= 0.50f) {
            const char* classNames[3] = {"Scratch(划痕)", "Chip(崩边)", "Stain(锈蚀)"};
            fprintf(stderr, "[WARN][YOLOv8] ⚠️ %s阈值=%.3f ≤ 0.50(3分类sigmoid噪声地板)"
                    " → 预期大量假阳性! 建议调高至≥0.55\n",
                    classNames[i], g_conf_thresholds[i]);
        }
    }
}
#endif /* !MOCK_MODE — 修复P0-4：Mock模式下由mock_engine.cpp提供空实现 */

void deinit_post_process() {
    g_class_names = nullptr;
}

// [BugFix-3] 设置跨类NMS开关
void set_cross_class_nms(bool enable) {
    g_cross_class_nms = enable;
    printf("[YOLOv8] 跨类NMS: %s (scratch↔chip互抑, stain>0.55保护)\n",
           enable ? "ON" : "OFF");
}

// [P0-Fault1-Fix] 设置模型期望的输入张量类型，实现INT8/FLOAT32/UINT8自动适配
void set_model_input_type(rknn_tensor_type type) {
    const char* typeName =
        type == RKNN_TENSOR_UINT8   ? "UINT8"  :
        type == RKNN_TENSOR_INT8    ? "INT8"   :
        type == RKNN_TENSOR_FLOAT32 ? "FLOAT32" : "UNKNOWN";
    printf("[YOLOv8] 设置模型输入类型覆盖: %s (原默认: UINT8)\n", typeName);
    g_input_type_override = type;
}

// [Fix C-1] 设置模型期望的输入张量数据布局，由RknnEngine::init()在读取模型属性后调用
void set_model_input_fmt(rknn_tensor_format fmt) {
    const char* fmtName =
        fmt == RKNN_TENSOR_NCHW ? "NCHW" :
        fmt == RKNN_TENSOR_NHWC ? "NHWC" : "UNKNOWN";
    printf("[YOLOv8] 设置模型输入布局: %s (替代硬编码NHWC)\n", fmtName);
    g_input_fmt = fmt;
    g_input_fmt_overridden = true;
}

// Audit Fix: [P1-11] 数值稳定的sigmoid实现，防止极负x时expf(-x)溢出为Inf
static inline float sigmoid(float x) {
    if (x >= 0.0f) {
        return 1.0f / (1.0f + expf(-x));
    } else {
        float ex = expf(x);
        return ex / (1.0f + ex);
    }
}

static float calculate_iou(const object_detect_result& a, const object_detect_result& b) {
    float x1 = std::max(a.box.left, b.box.left);
    float y1 = std::max(a.box.top, b.box.top);
    float x2 = std::min(a.box.right, b.box.right);
    float y2 = std::min(a.box.bottom, b.box.bottom);
    float w = x2 - x1;
    float h = y2 - y1;
    if (w <= 0 || h <= 0) return 0.0f;
    float inter = w * h;
    float area_a = (a.box.right - a.box.left) * (a.box.bottom - a.box.top);
    float area_b = (b.box.right - b.box.left) * (b.box.bottom - b.box.top);
    return inter / (area_a + area_b - inter);
}

static void nms(std::vector<object_detect_result>& input,
                std::vector<object_detect_result>& output,
                float threshold) {
    std::sort(input.begin(), input.end(), [](const object_detect_result& a, const object_detect_result& b) {
        return a.score > b.score;
    });
    std::vector<int> suppressed(input.size(), 0);
    for (size_t i = 0; i < input.size(); i++) {
        if (suppressed[i]) continue;
        output.push_back(input[i]);
        for (size_t j = i + 1; j < input.size(); j++) {
            if (suppressed[j]) continue;
            // [BugFix-3] 跨类NMS: class 0(划痕)↔class 1(崩边)互抑(边缘缺陷互斥)
            //   class 2(锈蚀/锈斑)仅在置信度>0.55时保护(真锈斑),
            //   低置信≤0.55的锈蚀框(噪声地板虚检)允许被跨类抑制清理
            if (input[i].class_id != input[j].class_id) {
                if (!g_cross_class_nms) continue;               // 类内抑制模式
                if (input[j].class_id == 2 && input[j].score > 0.55f) continue;  // 高置信锈蚀保护
            }
            if (calculate_iou(input[i], input[j]) > threshold) {
                suppressed[j] = 1;
            }
        }
    }
}

// 合并输出解析（单输出节点，适配YOLOv8 [1, 4+cls, 8400] 格式）
// [修复] 自适应维度映射: 比较倒数两维哪个=4+num_classes, 不依赖fmt字段
static int parse_output_merged(rknn_tensor_attr* out_attr, float* output_data,
                                std::vector<object_detect_result>& detections) {
    if (!out_attr || !output_data || out_attr->n_dims < 2) {
        printf("[YOLOv8] 无效的输出参数\n");
        return -1;
    }
    detections.clear();

    // 自适应维度检测: 取倒数两维, 其中一个=4+num_classes(通道), 另一个=锚点总数
    int expect_channels = 4 + g_num_classes;
    int nd = out_attr->n_dims;
    int dimA = out_attr->dims[nd - 2];
    int dimB = out_attr->dims[nd - 1];
    int num_anchors, num_channels;
    bool isNHWC;
    if (dimB == expect_channels) {
        num_channels = dimB; num_anchors = dimA; isNHWC = true;
    } else if (dimA == expect_channels) {
        num_channels = dimA; num_anchors = dimB; isNHWC = false;
    } else {
        printf("[YOLOv8] 输出通道数不匹配：期望 %d, dims[%d]=%d dims[%d]=%d\n",
               expect_channels, nd-2, dimA, nd-1, dimB);
        return -1;
    }

    // [诊断] 合并输出解析（仅前3帧打印，避免刷屏）
    {
        static int s_merged_diag = 0;
        if (s_merged_diag < 3) {
            int total_elements = num_anchors * num_channels;
            qDebug() << "[YOLOv8合并诊断]"
                     << "fmt:" << (int)out_attr->fmt
                     << "dims:[" << out_attr->dims[0] << "," << out_attr->dims[1] << ","
                     << out_attr->dims[2] << "," << out_attr->dims[3] << "]"
                     << "总网格数:" << num_anchors
                     << "每格通道数:" << num_channels
                     << "总元素数:" << total_elements;
            s_merged_diag++;
        }
    }

    // 模型输出前4通道为原图尺度(0~640)的cx/cy/w/h，无需stride缩放
    // 首帧诊断：跟踪置信度最高的网格
    static bool  s_first_diag = true;
    static int   s_best_i = -1;
    static float s_best_score = -1.0f;
    static float s_best_raw[7] = {0};
    static int   s_best_cls_id = 0;
    static float s_best_left = 0, s_best_top = 0, s_best_right = 0, s_best_bottom = 0;

    // [Batch-3 边界检查] 防止损坏模型输出导致num_anchors异常大→OOM/死循环
    if (num_anchors > 65536 || num_anchors <= 0 || num_channels <= 0 || num_channels > 512) {
        ENGINE_ERROR("YOLOv8", "输出维度异常! num_anchors=%d num_channels=%d (max=65536/512)",
              num_anchors, num_channels);
        return -1;
    }

    for (int i = 0; i < num_anchors; i++) {
        // 修复P0-3：根据isNHWC标志选择正确的维度索引方式
        //   NCHW: 通道优先存储 → data[c * num_anchors + i]
        //   NHWC: 锚点优先存储 → data[i * num_channels + c]
        float cx, cy, bw, bh;
        const float* cls_scores;
        if (isNHWC) {
            cx = output_data[i * num_channels + 0];
            cy = output_data[i * num_channels + 1];
            bw = output_data[i * num_channels + 2];
            bh = output_data[i * num_channels + 3];
            cls_scores = output_data + i * num_channels + 4;
        } else {
            cx = output_data[0 * num_anchors + i];
            cy = output_data[1 * num_anchors + i];
            bw = output_data[2 * num_anchors + i];
            bh = output_data[3 * num_anchors + i];
            cls_scores = output_data + 4 * num_anchors + i;
        }

        // 鲁棒性加固：过滤 nan / inf
        if (!isfinite(cx) || !isfinite(cy) || !isfinite(bw) || !isfinite(bh)) continue;

        // 分类分数（sigmoid）
        float max_score = 0.0f;
        int max_cls = 0;
        for (int cls = 0; cls < g_num_classes; cls++) {
            float score;
            if (isNHWC) {
                score = sigmoid(cls_scores[cls]);  // NHWC: 连续存储
            } else {
                score = sigmoid(cls_scores[cls * num_anchors]);  // NCHW: 跨步存储
            }
            if (score > max_score) { max_score = score; max_cls = cls; }
        }

        // 框坐标（原图尺度，直接使用模型输出值）
        float left   = cx - bw / 2.0f;
        float top    = cy - bh / 2.0f;
        float right  = cx + bw / 2.0f;
        float bottom = cy + bh / 2.0f;

        // [Fix M-1] 边界裁剪使用init阶段从RKNN tensor提取的实际模型尺寸(s_model_w/h)
        if (left   < 0.0f)               left   = 0.0f;
        if (top    < 0.0f)               top    = 0.0f;
        if (right  > (float)s_model_w)   right  = (float)s_model_w;
        if (bottom > (float)s_model_h)   bottom = (float)s_model_h;

        // 首帧诊断：前10个网格 + 跟踪最高置信度网格
        if (s_first_diag) {
            if (i < 10) {
                float r[7];
                // 修复P0-3：诊断输出也需根据isNHWC选择索引
                if (isNHWC) {
                    for (int c = 0; c < 7; c++) r[c] = output_data[i * num_channels + c];
                } else {
                    for (int c = 0; c < 7; c++) r[c] = output_data[c * num_anchors + i];
                }
                float raw_cls[3];
                for (int c = 0; c < 3; c++) {
                    if (isNHWC) raw_cls[c] = output_data[i * num_channels + 4 + c];
                    else        raw_cls[c] = cls_scores[c * num_anchors];
                }

                qDebug() << "[诊断网格]" << i
                         << "raw[0..6]:"
                         << r[0] << r[1] << r[2] << r[3] << r[4] << r[5] << r[6]
                         << "| 裁剪框:[" << left << "," << top << "," << right << "," << bottom << "]"
                         << "| raw_cls:" << raw_cls[0] << raw_cls[1] << raw_cls[2]
                         << "| score:" << max_score << "cls:" << max_cls;
            }
            if (max_score > s_best_score) {
                s_best_score = max_score;
                s_best_i = i;
                s_best_cls_id = max_cls;
                s_best_left = left; s_best_top = top;
                s_best_right = right; s_best_bottom = bottom;
                // 修复P0-3：最佳网格诊断也需根据isNHWC选择索引
                if (isNHWC) {
                    for (int c = 0; c < 7; c++) s_best_raw[c] = output_data[i * num_channels + c];
                } else {
                    for (int c = 0; c < 7; c++) s_best_raw[c] = output_data[c * num_anchors + i];
                }
            }
        }

        // [分级阈值] 使用分类别置信度阈值（与分离输出路径一致）
        if (max_score < g_conf_thresholds[max_cls]) continue;

        // 首帧诊断：打印前3个通过阈值的检测框坐标
        if (s_first_diag) {
            static int s_box_diag = 0;
            if (s_box_diag < 3) {
                qDebug() << "[解析输出] 检测框[" << s_box_diag << "]"
                         << "cls:" << max_cls << "conf:" << max_score
                         << "box:(" << left << "," << top << ")-("
                         << right << "," << bottom << ")"
                         << "WxH:" << (right - left) << "x" << (bottom - top);
                s_box_diag++;
            }
        }

        // 过滤退化框
        if (right <= left || bottom <= top) continue;

        object_detect_result det;
        det.box.left   = left;
        det.box.top    = top;
        det.box.right  = right;
        det.box.bottom = bottom;
        det.score = max_score;
        det.class_id = max_cls;
        det.name = g_class_names ? g_class_names[max_cls] : "unknown";
        detections.push_back(det);
    }

    // 首帧诊断：输出置信度最高的网格
    if (s_first_diag) {
        qDebug() << "[最高置信度] i:" << s_best_i
                 << "raw[0..6]:"
                 << s_best_raw[0] << s_best_raw[1] << s_best_raw[2] << s_best_raw[3]
                 << s_best_raw[4] << s_best_raw[5] << s_best_raw[6]
                 << "| 裁剪框:[" << s_best_left << "," << s_best_top << ","
                 << s_best_right << "," << s_best_bottom << "]"
                 << "| score:" << s_best_score << "cls:" << s_best_cls_id;
        s_first_diag = false;
    }
    return 0;
}
// 分离输出解析（3个检测头分别输出，YOLOv8 DFL解耦头格式）
//  【修复】不信任attr->fmt字段（RKNN运行时可能未正确设置），改用维度值自动推断布局
//  回归分支: 64通道 = 4边 × 16个DFL分布bin
//  分类分支: g_num_classes通道
static int parse_output_separated(rknn_tensor_attr* out_attrs, int output_num,
                                   float* output_data[],
                                   std::vector<object_detect_result>& detections) {
    static const int strides[] = {8, 16, 32};
    static const int stride_num = sizeof(strides) / sizeof(strides[0]);
    static const int DFL_BINS     = 16;
    static const int REG_CHANNELS = 4 * DFL_BINS;      // 64
    static const int TOTAL_CH     = REG_CHANNELS + 3;   // 67（3类别上限）

    if (!out_attrs || !output_data || output_num != stride_num) {
        printf("[YOLOv8] 无效的分离输出参数\n");
        return -1;
    }
    detections.clear();

    // [诊断] 执行分离输出解析（仅首帧打印1次）
    {
        static int s_separated_diag = 0;
        if (s_separated_diag < 1) {
            qDebug() << "[YOLOv8诊断] 执行分离输出解析 parse_output_separated，输出数:" << output_num;
            s_separated_diag++;
        }
    }

    for (int s = 0; s < stride_num; s++) {
        int stride = strides[s];
        rknn_tensor_attr* attr = &out_attrs[s];
        float* data = output_data[s];
        if (!data || attr->n_dims < 3) continue;

        // ===== [修复] 自动推断张量布局（不信任attr->fmt） =====
        // 遍历dims[1..n_dims-1]，找到≈TOTAL_CH的维度=通道维，其余为H/W
        int grid_h = 0, grid_w = 0, num_channels = 0;
        bool is_nchw = false;
        {
            // 收集dims[1..N-1]（跳过batch维）
            int nd = attr->n_dims;
            int vals[4] = {0,0,0,0}, nv = 0;
            for (int d = 1; d < nd && nv < 4; d++) {
                vals[nv++] = attr->dims[d];
            }
            // 寻找通道维：最接近TOTAL_CH的维度
            int ch_dim = -1;
            int best_diff = 9999;
            for (int k = 0; k < nv; k++) {
                int diff = abs(vals[k] - TOTAL_CH);
                // 也接受接近REG_CHANNELS（64）或g_num_classes（3）的作为通道维
                int diff2 = abs(vals[k] - REG_CHANNELS);
                int diff3 = abs(vals[k] - g_num_classes);
                int min_diff = diff;
                if (diff2 < min_diff) min_diff = diff2;
                if (diff3 < min_diff) min_diff = diff3;
                if (min_diff < best_diff) { best_diff = min_diff; ch_dim = k; }
            }
            if (ch_dim < 0) ch_dim = (nv >= 3) ? 2 : 0;  // 兜底
            num_channels = vals[ch_dim];
            // H/W取其余维度
            int hw[2], hw_idx = 0;
            for (int k = 0; k < nv; k++) {
                if (k != ch_dim && hw_idx < 2) hw[hw_idx++] = vals[k];
            }
            grid_h = (hw_idx > 0) ? hw[0] : 1;
            grid_w = (hw_idx > 1) ? hw[1] : 1;
            is_nchw = (ch_dim == 0);  // 通道维在H/W之前 → NCHW
        }

        int grid_num = grid_h * grid_w;
        // total_elements = grid_num * num_channels（用于边界校验）
        int total_elems = grid_num * num_channels;

        // [修复] 通道顺序推断：标准YOLOv8为reg在前、cls在后
        //  若num_channels接近REG_CHANNELS+g_num_classes(67)，cls_offset=64
        //  若num_channels接近g_num_classes(3)   ，则为分离的分类头（不处理）
        int cls_offset = REG_CHANNELS;  // 默认: 回归64通道在前
        if (num_channels < REG_CHANNELS) {
            // 通道数不足64，可能是分类在前的非标准排布
            cls_offset = g_num_classes;
            // Audit Fix: [C-4] 非标准通道排布诊断告警——确认模型输出是否与YOLOv8标准一致
            static int s_clsOffsetWarned = 0;
            if (s_clsOffsetWarned < 3) {
                printf("[YOLOv8] WARNING: 检测头%d 通道数=%d < 64, 推断cls_offset=%d(分类在前). "
                       "若此推断与模型实际排布不符,将导致全部缺陷漏检!\n",
                       s, num_channels, cls_offset);
                s_clsOffsetWarned++;
            }
        }

        // 诊断打印（每头仅首帧一次）
        {
            static int s_diag_printed[3] = {0,0,0};
            if (!s_diag_printed[s]) {
                s_diag_printed[s] = 1;
                printf("[YOLOv8] 检测头%d: stride=%d dims=[", s, stride);
                for (int d = 0; d < attr->n_dims; d++)
                    printf("%d%s", attr->dims[d], d < attr->n_dims-1 ? "," : "");
                printf("] fmt=%d 推断: %s grid=%dx%d ch=%d cls_offset=%d total=%d\n",
                       (int)attr->fmt, is_nchw ? "NCHW" : "NHWC",
                       grid_h, grid_w, num_channels, cls_offset, total_elems);
            }
        }

        // [诊断] 每头信息（每头仅前3帧打印，避免刷屏）
        {
            static int s_head_diag[3] = {0, 0, 0};
            if (s_head_diag[s] < 3) {
                qDebug() << "[YOLOv8诊断] 检测头" << s
                         << "stride:" << stride
                         << "fmt:" << (int)attr->fmt
                         << "dims:[" << attr->dims[0] << "," << attr->dims[1] << ","
                         << attr->dims[2] << "," << attr->dims[3] << "]"
                         << "grid:" << grid_h << "x" << grid_w
                         << "channels:" << num_channels;
                s_head_diag[s]++;
            }
        }

        // 通道数校验：必须包含回归64通道
        if (num_channels < REG_CHANNELS) {
            printf("[YOLOv8] 检测头%d通道数%d不足64，跳过\n", s, num_channels);
            continue;
        }

        for (int i = 0; i < grid_num; i++) {
            int gx = i % grid_w;
            int gy = i / grid_w;

            // ===== DFL回归解码 =====
            float dists[4];
            bool dfl_valid = true;
            for (int side = 0; side < 4 && dfl_valid; side++) {
                float logits[DFL_BINS];
                float max_val = -1e9f;
                for (int b = 0; b < DFL_BINS; b++) {
                    int ch = side * DFL_BINS + b;
                    int idx;
                    if (is_nchw) {
                        idx = ch * grid_num + i;
                    } else {
                        idx = i * num_channels + ch;
                    }
                    // 边界保护
                    if (idx < 0 || idx >= total_elems) { logits[b] = 0.0f; continue; }
                    logits[b] = data[idx];
                    // 数值合法性：过滤inf/nan
                    if (!isfinite(logits[b])) { dfl_valid = false; break; }
                    if (logits[b] > max_val) max_val = logits[b];
                }
                if (!dfl_valid) break;

                float sum_exp = 0.0f, weighted = 0.0f;
                for (int b = 0; b < DFL_BINS; b++) {
                    float e = expf(logits[b] - max_val);
                    sum_exp += e;
                    weighted += e * (float)b;
                }
                dists[side] = (sum_exp > 0.0f) ? (weighted / sum_exp) : 0.0f;
                // 裁剪到合法范围
                if (dists[side] < 0.0f)  dists[side] = 0.0f;
                if (dists[side] > 15.0f) dists[side] = 15.0f;
            }
            if (!dfl_valid) continue;

            // 像素坐标（裁剪到模型输入范围 MODEL_W×MODEL_H, 当前=640×640）
            // Audit Fix: [M-4] 硬编码640有rknn_engine.cpp尺寸校验兜底, 不匹配模型将被拒绝加载.
            float cx = ((float)gx + 0.5f) * (float)stride;
            float cy = ((float)gy + 0.5f) * (float)stride;
            float left   = cx - dists[0] * (float)stride;
            float top    = cy - dists[1] * (float)stride;
            float right  = cx + dists[2] * (float)stride;
            float bottom = cy + dists[3] * (float)stride;
            // 裁剪 + 数值校验
            if (left   < 0.0f)   left   = 0.0f;
            if (top    < 0.0f)   top    = 0.0f;
            // [Fix M-1] 使用实际模型尺寸替代硬编码640
            if (right  > (float)s_model_w) right  = (float)s_model_w;
            if (bottom > (float)s_model_h) bottom = (float)s_model_h;
            if (!isfinite(left) || !isfinite(top) || !isfinite(right) || !isfinite(bottom)) continue;
            if (right <= left || bottom <= top) continue;

            // ===== 分类分数读取 =====
            float max_score = 0.0f;
            int max_cls = 0;
            for (int cls = 0; cls < g_num_classes; cls++) {
                int idx;
                if (is_nchw) {
                    idx = (cls_offset + cls) * grid_num + i;
                } else {
                    idx = i * num_channels + cls_offset + cls;
                }
                if (idx < 0 || idx >= total_elems) continue;
                float raw = data[idx];
                if (!isfinite(raw)) continue;
                float score = sigmoid(raw);
                if (score > max_score) { max_score = score; max_cls = cls; }
            }

            if (max_score < g_conf_thresholds[max_cls]) continue;

            object_detect_result det;
            det.box.left   = left;
            det.box.top    = top;
            det.box.right  = right;
            det.box.bottom = bottom;
            det.score      = max_score;
            det.class_id   = max_cls;
            det.name       = g_class_names ? g_class_names[max_cls] : "unknown";
            detections.push_back(det);
        }
    }
    return 0;
}

// [P0-Fault1-Fix] 校验RKNN模型输出类别数与代码期望值是否一致
//   在main.cpp启动自检阶段调用，不一致则终止启动，防止模型与代码不匹配导致误检/漏检
// [Fix R2] 模型完整性校验：单次rknn_init完成「类别数 + 归一化参数 + 输入类型」三项校验
//   旧实现分为两个独立函数各调用一次rknn_init→rknn_destroy, 加上正式引擎加载共三次rknn_init。
//   RK3588 NPU驱动在快速init→destroy→init循环中存在DMA buffer回收延迟, 导致第2/3次init失败。
//   修复: 合并为单次rknn_init完成全部元数据查询, 消除重复加载。
//
//   返回值语义（位掩码, 可叠加）:
//     0             = 全部通过
//     -1            = rknn_init / rknn_query 硬件级失败（模型文件损坏、路径错误、NPU驱动异常）
//     -2            = 输出通道数与代码期望类别数不一致
//     -3            = 归一化参数与模型输入类型语义不兼容（FLOAT32模型但配置非identity归一化）
//
//   调用方(main.cpp)根据返回值组合判断是否拒绝启动。
int validate_rknn_model_classes(const char* model_path, int expected_num_classes) {
    // [Fix R2] 归一化参数从ConfigManager读取（与main.cpp传递一致）
    float meanR = ConfigManager::instance()
        .getValue("Model/NormalizeMeanR", 0.0f).toFloat();
    float meanG = ConfigManager::instance()
        .getValue("Model/NormalizeMeanG", 0.0f).toFloat();
    float meanB = ConfigManager::instance()
        .getValue("Model/NormalizeMeanB", 0.0f).toFloat();
    float stdR = ConfigManager::instance()
        .getValue("Model/NormalizeStdR", 255.0f).toFloat();
    float stdG = ConfigManager::instance()
        .getValue("Model/NormalizeStdG", 255.0f).toFloat();
    float stdB = ConfigManager::instance()
        .getValue("Model/NormalizeStdB", 255.0f).toFloat();

    if (!model_path || expected_num_classes <= 0) {
        fprintf(stderr, "[ERROR][YOLOv8] validate_rknn_model_classes: 无效参数\n");
        return -1;
    }

    printf("[YOLOv8] ========== 启动自检: 模型完整性校验 ==========\n");
    printf("[YOLOv8] 期望类别数=%d, 模型=%s\n", expected_num_classes, model_path);
    printf("[YOLOv8] 配置归一化: mean=[%.1f,%.1f,%.1f] std=[%.1f,%.1f,%.1f]\n",
           meanR, meanG, meanB, stdR, stdG, stdB);

    // ===== 1. 单次临时加载模型（仅查询元数据，不分配推理buffer）=====
    rknn_context ctx = 0;
    int ret = rknn_init(&ctx, (void*)model_path, 0, 0, nullptr);
    if (ret < 0) {
        fprintf(stderr, "[ERROR][YOLOv8] 模型加载失败: rknn_init错误码=%d, 模型文件=%s\n",
                ret, model_path);
        fprintf(stderr, "[ERROR][YOLOv8] 排查: 1)文件完整性 2)RKNN SDK版本 3)dmesg|grep rknpu\n");
        return -1;
    }

    // ===== 2. 查询IO数量 =====
    rknn_input_output_num io_num;
    ret = rknn_query(ctx, RKNN_QUERY_IN_OUT_NUM, &io_num, sizeof(io_num));
    if (ret < 0) {
        fprintf(stderr, "[ERROR][YOLOv8] 查询IO数量失败, 错误码=%d\n", ret);
        rknn_destroy(ctx);
        return -1;
    }

    // ===== 3. 查询输入属性（归一化参数兼容性校验）=====
    rknn_tensor_attr input_attr;
    memset(&input_attr, 0, sizeof(input_attr));
    input_attr.index = 0;
    ret = rknn_query(ctx, RKNN_QUERY_INPUT_ATTR, &input_attr, sizeof(input_attr));
    if (ret < 0) {
        fprintf(stderr, "[ERROR][YOLOv8] 查询输入属性失败, 错误码=%d\n", ret);
        rknn_destroy(ctx);
        return -1;
    }

    // 打印模型信息
    {
        const char* typeStr =
            input_attr.type == RKNN_TENSOR_UINT8   ? "UINT8"  :
            input_attr.type == RKNN_TENSOR_FLOAT32 ? "FLOAT32" :
            input_attr.type == RKNN_TENSOR_INT8    ? "INT8"   : "UNKNOWN";
        int h, w, c;
        if (input_attr.fmt == RKNN_TENSOR_NCHW) {
            c = input_attr.dims[1]; h = input_attr.dims[2]; w = input_attr.dims[3];
        } else {
            h = input_attr.dims[1]; w = input_attr.dims[2]; c = input_attr.dims[3];
        }
        printf("[YOLOv8] 模型输入: %s %s, 尺寸=%dx%dx%d\n",
               typeStr,
               input_attr.fmt == RKNN_TENSOR_NCHW ? "NCHW" : "NHWC",
               w, h, c);
    }

    // --- 归一化参数兼容性校验 ---
    bool is_identity =
        (meanR == 0.0f && meanG == 0.0f && meanB == 0.0f) &&
        (stdR == 255.0f && stdG == 255.0f && stdB == 255.0f);
    bool norm_mismatch = false;

    if (input_attr.type == RKNN_TENSOR_FLOAT32) {
        if (!is_identity) {
            norm_mismatch = true;  // FLOAT32模型 + 非identity归一化 → 代码不支持
        }
    }
    // UINT8/INT8量化模型: 归一化已嵌入, 配置仅文档记录, 不做硬拒绝
    // ===== 4. 查询输出属性（类别数校验）=====
    int expected_channels = 4 + expected_num_classes;
    bool class_mismatch = false;
    QString detailMsg;

    for (int i = 0; i < io_num.n_output && i < 3; i++) {
        rknn_tensor_attr attr;
        memset(&attr, 0, sizeof(attr));
        attr.index = i;
        ret = rknn_query(ctx, RKNN_QUERY_OUTPUT_ATTR, &attr, sizeof(attr));
        if (ret < 0) continue;

        int nd = attr.n_dims;
        int last_dim  = (nd >= 1) ? attr.dims[nd - 1] : 0;
        int prev_dim  = (nd >= 2) ? attr.dims[nd - 2] : 0;

        bool merged_check = (prev_dim == expected_channels || last_dim == expected_channels);
        bool separated_check = (last_dim >= 64 && (last_dim - 64) == expected_num_classes);

        if (!merged_check && !separated_check) {
            class_mismatch = true;
            detailMsg += QString(" 输出%d: dims末尾=%d/%d, 期望通道=%d(合并) 或 %d+%d类(分离)\n")
                .arg(i).arg(prev_dim).arg(last_dim)
                .arg(expected_channels).arg(64).arg(expected_num_classes);
        }
    }

    // ===== 5. 清理临时上下文 =====
    rknn_destroy(ctx);

    // ===== 6. 汇总结果 =====
    if (norm_mismatch) {
        fprintf(stderr, "[ERROR][YOLOv8] ========== 归一化参数不兼容 ==========\n");
        fprintf(stderr, "[ERROR][YOLOv8] 模型输入类型=FLOAT32, "
                "配置归一化=mean[%.1f,%.1f,%.1f] std[%.1f,%.1f,%.1f]\n",
                meanR, meanG, meanB, stdR, stdG, stdB);
        fprintf(stderr, "[ERROR][YOLOv8] 当前推理代码仅支持 x/255.0f 归一化 "
                "(mean=[0,0,0], std=[255,255,255])\n");
        fprintf(stderr, "[ERROR][YOLOv8] 解决: 1)重新导出RKNN模型设置mean=[0,0,0] std=[255,255,255]\n");
        fprintf(stderr, "[ERROR][YOLOv8]       2)或修正system_config.ini归一化配置项\n");
        fprintf(stderr, "[ERROR][YOLOv8] ===========================================\n");
    }

    if (class_mismatch) {
        fprintf(stderr, "[ERROR][YOLOv8] ========== 模型类别数校验失败 ==========\n");
        fprintf(stderr, "[ERROR][YOLOv8] 代码期望类别数: %d (scratch=0, chip=1, stain=2)\n",
                expected_num_classes);
        fprintf(stderr, "[ERROR][YOLOv8] 模型实际输出维度不匹配, 详情:\n%s",
                qPrintable(detailMsg));
        fprintf(stderr, "[ERROR][YOLOv8] 解决: 重新训练/导出模型使类别数=%d\n",
                expected_num_classes);
        fprintf(stderr, "[ERROR][YOLOv8] ===========================================\n");
    }

    if (!norm_mismatch && !class_mismatch) {
        printf("[YOLOv8] ✅ 模型完整性校验通过: 类别数=%d类, 归一化兼容\n",
               expected_num_classes);
        return 0;
    }

    // 返回组合错误码
    if (norm_mismatch && class_mismatch) return -5;   // 两者都不通过
    if (norm_mismatch)                 return -3;    // 仅归一化不匹配
    return -2;                                       // 仅类别数不匹配
}

int init_yolov8_model(const char* model_path, rknn_app_context_t* app_ctx, int npu_core_num) {
    if (!model_path || !app_ctx) {
        printf("[YOLOv8] 无效的初始化参数\n");
        return -1;
    }
    memset(app_ctx, 0, sizeof(rknn_app_context_t));

    // 1. 加载RKNN模型 (flag=1启用性能统计, extend=nullptr使用默认配置)
    int ret = rknn_init(&app_ctx->ctx, (void*)model_path, 0, RKNN_FLAG_COLLECT_PERF_MASK, nullptr);
    if (ret < 0) {
        /* 新版SDK兼容: RKNN_FLAG_COLLECT_PERF_MASK可能未定义, 回退flag=0 */
        ret = rknn_init(&app_ctx->ctx, (void*)model_path, 0, 0, nullptr);
        if (ret < 0) {
            printf("[YOLOv8] rknn_init 失败，错误码：%d\n", ret);
            return -1;
        }
    }

    // 2. 设置NPU核心数 (三核并行: RKNN_NPU_CORE_0_1_2 = 0x07)
    rknn_core_mask core_mask;
    switch (npu_core_num) {
        case 1: core_mask = RKNN_NPU_CORE_0; break;
        case 2: core_mask = RKNN_NPU_CORE_1; break;
        case 3: core_mask = RKNN_NPU_CORE_0_1_2; break;
        default: core_mask = RKNN_NPU_CORE_AUTO; break;
    }
    ret = rknn_set_core_mask(app_ctx->ctx, core_mask);
    if (ret < 0) {
        printf("[YOLOv8] 设置NPU核心掩码失败，错误码：%d\n", ret);
        // 非致命错误，继续运行
    }

    // 3. 查询输入输出数量
    rknn_input_output_num io_num;
    ret = rknn_query(app_ctx->ctx, RKNN_QUERY_IN_OUT_NUM, &io_num, sizeof(io_num));
    if (ret < 0) {
        printf("[YOLOv8] 查询输入输出数量失败\n");
        rknn_destroy(app_ctx->ctx);
        return -1;
    }
    app_ctx->input_num = io_num.n_input;
    app_ctx->output_num = io_num.n_output;

    // 支持1个合并输出或3个分离输出
    if (app_ctx->output_num != 1 && app_ctx->output_num != 3) {
        printf("[YOLOv8] 不支持的输出数量：%d（期望1或3）\n", app_ctx->output_num);
        rknn_destroy(app_ctx->ctx);
        return -1;
    }

    // 4. 查询输入属性
    app_ctx->input_attrs = (rknn_tensor_attr*)calloc(app_ctx->input_num, sizeof(rknn_tensor_attr));
    for (int i = 0; i < app_ctx->input_num; i++) {
        app_ctx->input_attrs[i].index = i;
        ret = rknn_query(app_ctx->ctx, RKNN_QUERY_INPUT_ATTR, &app_ctx->input_attrs[i], sizeof(rknn_tensor_attr));
        if (ret < 0) {
            printf("[YOLOv8] 查询输入 %d 属性失败\n", i);
            free(app_ctx->input_attrs);
            rknn_destroy(app_ctx->ctx);
            return -1;
        }
    }

    // 5. 查询输出属性
    app_ctx->output_attrs = (rknn_tensor_attr*)calloc(app_ctx->output_num, sizeof(rknn_tensor_attr));
    for (int i = 0; i < app_ctx->output_num; i++) {
        app_ctx->output_attrs[i].index = i;
        ret = rknn_query(app_ctx->ctx, RKNN_QUERY_OUTPUT_ATTR, &app_ctx->output_attrs[i], sizeof(rknn_tensor_attr));
        if (ret < 0) {
            printf("[YOLOv8] 查询输出 %d 属性失败\n", i);
            free(app_ctx->output_attrs);
            free(app_ctx->input_attrs);
            rknn_destroy(app_ctx->ctx);
            return -1;
        }
    }

    // [Fix M-1] 从RKNN输入张量属性中提取模型宽高, 供推理裁剪使用(替代硬编码640)
    if (app_ctx->input_attrs[0].fmt == RKNN_TENSOR_NCHW) {
        s_model_h = app_ctx->input_attrs[0].dims[2];  // NCHW: [B, C, H, W]
        s_model_w = app_ctx->input_attrs[0].dims[3];
    } else {
        s_model_h = app_ctx->input_attrs[0].dims[1];  // NHWC: [B, H, W, C]
        s_model_w = app_ctx->input_attrs[0].dims[2];
    }

    printf("[YOLOv8] 模型初始化成功：输入 %d 个，输出 %d 个，输入格式：%s，尺寸：%dx%d，NPU核心数：%d\n",
           app_ctx->input_num, app_ctx->output_num,
           app_ctx->input_attrs[0].fmt == RKNN_TENSOR_NCHW ? "NCHW" : "NHWC",
           s_model_w, s_model_h, npu_core_num);
    return 0;
}

int inference_yolov8_model(rknn_app_context_t* app_ctx, image_buffer_t* img, object_detect_result_list* results) {
    if (!app_ctx || !img || !results || !img->virt_addr) {
        printf("[YOLOv8] 无效的推理参数\n");
        return -1;
    }
    memset(results, 0, sizeof(object_detect_result_list));

    // 检查输入图像格式
    if (img->format != IMAGE_FORMAT_RGB_888) {
        printf("[YOLOv8] 仅支持 RGB888 输入格式\n");
        return -1;
    }

    // [RKNN原始输出] 首次推理打印输入格式 + 生效阈值(一次性)
    {
        static bool s_firstInferDiag = true;
        if (s_firstInferDiag) {
            s_firstInferDiag = false;
            const char* typeStr =
                g_input_type_override == RKNN_TENSOR_UINT8   ? "UINT8"  :
                g_input_type_override == RKNN_TENSOR_INT8    ? "INT8"   :
                g_input_type_override == RKNN_TENSOR_FLOAT32 ? "FLOAT32" : "UNKNOWN";
            qDebug() << "[RKNN原始输出] ====== 首次推理输入格式确认 ======";
            qDebug() << "[RKNN原始输出] 输入类型:" << typeStr
                     << "| 数据源:" << (g_input_type_override == RKNN_TENSOR_UINT8 ? "UINT8原始像素[0,255]" :
                                       g_input_type_override == RKNN_TENSOR_INT8  ? "INT8偏移[-128,127]" :
                                       "FLOAT32归一化[0,1]");
            qDebug() << "[RKNN原始输出] 生效阈值 | scratch:" << g_conf_thresholds[0]
                     << "chip:" << g_conf_thresholds[1] << "stain:" << g_conf_thresholds[2]
                     << "| NMS:" << g_nms_threshold;
            qDebug() << "[RKNN原始输出] 输入图像 | 尺寸:" << img->width << "x" << img->height
                     << "| 格式:RGB888 | 大小:" << img->size << "bytes";
            qDebug() << "[RKNN原始输出] ==========================================";
        }
    }

    // 【修复P0-6】根据张量格式(NCHW/NHWC)正确索引H/W维度计算期望输入尺寸
    // NCHW: dims[0]=batch, dims[1]=channels, dims[2]=H, dims[3]=W
    // NHWC: dims[0]=batch, dims[1]=H, dims[2]=W, dims[3]=channels
    int expected_size;
    if (app_ctx->input_attrs[0].fmt == RKNN_TENSOR_NCHW) {
        expected_size = app_ctx->input_attrs[0].dims[2] * app_ctx->input_attrs[0].dims[3]
                        * app_ctx->input_attrs[0].dims[1];
    } else { // NHWC
        expected_size = app_ctx->input_attrs[0].dims[1] * app_ctx->input_attrs[0].dims[2]
                        * app_ctx->input_attrs[0].dims[3];
    }
    if (img->size != expected_size) {
        printf("[YOLOv8] 输入尺寸不匹配：期望 %d 字节 (fmt=%s)，实际 %d 字节\n",
               expected_size,
               app_ctx->input_attrs[0].fmt == RKNN_TENSOR_NCHW ? "NCHW" : "NHWC",
               img->size);
        return -1;
    }

    // 1. 设置输入张量
    // [P0-Fault1-Fix] 根据模型实际输入类型自动适配，不再硬编码UINT8
    rknn_input inputs[1];
    memset(inputs, 0, sizeof(inputs));
    inputs[0].index = 0;
    /* [Fix C-1] 输入张量fmt使用模型实际布局(通过rknn_query自动检测),
     *   替代硬编码RKNN_TENSOR_NHWC。若模型以NCHW导出而代码强制NHWC,
     *   SDK会跳过自动格式转换导致数据布局不匹配→静默推理错误。
     *   默认值仍为NHWC(相机数据天然HWC布局, 与大多数RKNN导出一致)。 */
    inputs[0].fmt  = g_input_fmt;

    // 临时float缓冲区（模型期望FLOAT32时需要归一化UINT8→FLOAT32）
    float* float_input_buf = nullptr;

    if (g_input_type_override == RKNN_TENSOR_FLOAT32) {
        // 模型期望FLOAT32 [0,1]归一化输入，当前送入UINT8 [0,255]原始像素
        // 自动适配：分配临时float缓冲区，逐像素除以255.0f
        int pixel_count = img->size;  // RGB888: W*H*3 bytes
        float_input_buf = (float*)malloc(pixel_count * sizeof(float));
        if (!float_input_buf) {
            fprintf(stderr, "[ERROR][YOLOv8] FLOAT32适配: malloc(%d floats)失败\n", pixel_count);
            return -1;
        }
        uint8_t* src = (uint8_t*)img->virt_addr;
        for (int i = 0; i < pixel_count; i++) {
            float_input_buf[i] = (float)src[i] / 255.0f;
        }
        inputs[0].type = RKNN_TENSOR_FLOAT32;
        inputs[0].size = pixel_count * sizeof(float);
        inputs[0].buf  = float_input_buf;
        fprintf(stderr, "[INFO][YOLOv8] FLOAT32自动适配: UINT8[0,255]→FLOAT32[0,1], "
                "像素数=%d, 临时缓冲=%zu字节\n",
                pixel_count, pixel_count * sizeof(float));
    } else if (g_input_type_override == RKNN_TENSOR_INT8) {
        // [Fix R1] 修复INT8手动转换Bug:
        //   旧实现手动执行 x-128 偏移将UINT8映射到INT8(-128~127), 但RKNN INT8量化模型
        //   导出时已嵌入per-layer量化参数(zero_point/scale), 驱动层识别输入类型后自动处理
        //   量化/反量化转换。手动-128会与Runtime的量化偏移叠加, 造成双重偏移→推理完全错误。
        //   正确做法: 与UINT8路径相同, 送入原始UINT8像素, Runtime根据模型内置量化参数自动转换。
        //   参考: Rockchip RKNN Toolkit2文档§3.4 "量化模型输入为原始uint8, 禁止手动转换"。
        inputs[0].type = RKNN_TENSOR_UINT8;
        inputs[0].size = img->size;
        inputs[0].buf  = img->virt_addr;
        fprintf(stderr, "[INFO][YOLOv8] INT8量化模型: UINT8直传(禁止手动x-128偏移), "
                "Runtime自动根据内置量化参数(zero_point/scale)处理量化反量化\n");
    } else {
        // 默认：UINT8直传（最常见场景，RKNN量化模型内置归一化参数）
        inputs[0].type = RKNN_TENSOR_UINT8;
        inputs[0].size = img->size;
        inputs[0].buf  = img->virt_addr;
    }

    // Audit Fix: [P1-9] inputs[]为单元素数组，传入1而非app_ctx->input_num
    int ret = rknn_inputs_set(app_ctx->ctx, 1, inputs);

    // [P0-Fault1-Fix] 释放FLOAT32自动适配的临时缓冲区
    //   rknn_inputs_set()内部已拷贝数据，临时buffer可安全释放
    // [Fix R1] INT8路径已修复为UINT8直传, 不再分配临时缓冲区, 该释放逻辑已移除
    if (float_input_buf) {
        free(float_input_buf);
        float_input_buf = nullptr;
    }

    if (ret < 0) {
        printf("[YOLOv8] 设置输入失败，错误码：%d\n", ret);
        return -1;
    }

    // 2. 执行推理 — [CRITICAL-2 Fix] 异步线程+超时保护
    //    rknn_run是阻塞调用, NPU挂死时永不返回→推理线程永久阻塞→全系统冻结。
    //    封装在std::thread异步线程中, 主线程wait_for超时后返回错误,
    //    不销毁已挂死的线程(内核态ioctl阻塞), 由上层触发NPU上下文重置。
    {
        s_async_infer_done.store(false, std::memory_order_release);
        s_async_infer_ret.store(-1, std::memory_order_release);

        std::thread infer_thread([ctx = app_ctx->ctx]() {
            int r = rknn_run(ctx, nullptr);
            s_async_infer_ret.store(r, std::memory_order_release);
            s_async_infer_done.store(true, std::memory_order_release);
        });

        // 轮询等待完成(每5ms检查一次, 避免condition_variable与detach的兼容问题)
        auto deadline = std::chrono::steady_clock::now()
                        + std::chrono::milliseconds(g_npu_infer_timeout_ms);
        bool timed_out = false;
        while (!s_async_infer_done.load(std::memory_order_acquire)) {
            if (std::chrono::steady_clock::now() > deadline) {
                timed_out = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }

        if (timed_out) {
            // [Fix C-1] 超时: detach线程(线程在内核态阻塞, 无法join),
            //   标记NPU上下文"脏"→阻止同ctx重试, 计数并返回错误。
            infer_thread.detach();
            s_npu_ctx_stale.store(true, std::memory_order_release);
            int tc = s_npu_timeout_count.fetch_add(1, std::memory_order_relaxed) + 1;
            fprintf(stderr, "[ERROR][YOLOv8] rknn_run超时! 阈值=%dms, ctx已标记stale, 超时%d次\n",
                    g_npu_infer_timeout_ms, tc);
            fprintf(stderr, "[ERROR][YOLOv8] NPU可能挂死, 已detach异步线程, "
                    "上层将触发NPU上下文重置\n");
            ret = -1;
        } else {
            // 正常完成: join线程, 读取返回值
            infer_thread.join();
            ret = s_async_infer_ret.load(std::memory_order_acquire);
            if (ret < 0) {
                printf("[YOLOv8] 执行推理失败，错误码：%d\n", ret);
            }
        }
    }
    if (ret < 0) {
        return -1;
    }

    // 3. 获取输出结果（want_float=1 自动完成INT8反量化）
    rknn_output outputs[3];
    memset(outputs, 0, sizeof(outputs));
    for (int i = 0; i < app_ctx->output_num; i++) {
        outputs[i].index = i;
        outputs[i].want_float = 1;
    }
    ret = rknn_outputs_get(app_ctx->ctx, app_ctx->output_num, outputs, nullptr);
    if (ret < 0) {
        printf("[YOLOv8] 获取输出失败，错误码：%d\n", ret);
        /* rknn_outputs_get失败时outputs未获取, 无需release */
        return -1;
    }

    /* P0: RAII守卫 — 确保任何退出路径都释放rknn_outputs */
    struct OutputGuard {
        rknn_context ctx;
        int num;
        rknn_output* outs;
        bool released;
        OutputGuard(rknn_context c, int n, rknn_output* o) : ctx(c), num(n), outs(o), released(false) {}
        ~OutputGuard() { if (!released && outs) { rknn_outputs_release(ctx, num, outs); } }
        void dismiss() { released = true; }
    } outputGuard(app_ctx->ctx, app_ctx->output_num, outputs);

    // 4. 后处理：解析输出 + NMS
    std::vector<object_detect_result> raw_detections;
    std::vector<object_detect_result> nms_results;

    if (app_ctx->output_num == 1) {
        ret = parse_output_merged(&app_ctx->output_attrs[0], (float*)outputs[0].buf, raw_detections);
    } else {
        float* out_data[3];
        for (int i = 0; i < app_ctx->output_num; i++) {
            out_data[i] = (float*)outputs[i].buf;
        }
        ret = parse_output_separated(app_ctx->output_attrs, app_ctx->output_num, out_data, raw_detections);
    }

    if (ret != 0) {
        return -1;  /* OutputGuard自动释放 */
    }

    // [RKNN原始输出] NMS前统计 — 每30帧打印置信度分布 + 分类别看阈值效果
    {
        static int s_nmsDiagCnt = 0; s_nmsDiagCnt++;
        if (s_nmsDiagCnt % 30 == 0 && !raw_detections.empty()) {
            // 分类别统计
            int perCls[3] = {0,0,0}; float minC[3]={1,1,1}, maxC[3]={0,0,0}, sumC[3]={0,0,0};
            for (auto& d : raw_detections) {
                int c = d.class_id; if (c<0||c>2) continue;
                perCls[c]++;
                if (d.score < minC[c]) minC[c] = d.score;
                if (d.score > maxC[c]) maxC[c] = d.score;
                sumC[c] += d.score;
            }
            qDebug() << "[RKNN原始输出] NMS前统计(帧#" << s_nmsDiagCnt << ") | 总框:" << raw_detections.size();
            for (int c=0; c<3; c++) {
                if (perCls[c] > 0) {
                    qDebug() << "[RKNN原始输出]   class" << c
                             << "| 框数:" << perCls[c]
                             << "| conf:[" << minC[c] << "~" << maxC[c]
                             << "] 均值:" << (sumC[c]/perCls[c])
                             << "| 阈值:" << g_conf_thresholds[c]
                             << (minC[c] < g_conf_thresholds[c] ? " ⚠️有框低于阈值!" : " ✅全部通过阈值");
                }
            }
            // 硬编码阈值对比: conf≥0.85时剩余多少框
            int hard85 = 0;
            for (auto& d : raw_detections) if (d.score >= 0.85f) hard85++;
            qDebug() << "[RKNN原始输出]   若阈值=0.85 → 仅" << hard85 << "框存活 | 阈值=0.70 → "
                     << std::count_if(raw_detections.begin(), raw_detections.end(),
                        [](auto& d){return d.score>=0.70f;}) << "框存活";
        }
    }

    // 执行NMS
    nms(raw_detections, nms_results, g_nms_threshold);

    // [RKNN原始输出] NMS后统计
    {
        static int s_nmsAfterDiag = 0; s_nmsAfterDiag++;
        if (s_nmsAfterDiag % 30 == 0) {
            qDebug() << "[RKNN原始输出] NMS后(帧#" << s_nmsAfterDiag << ") | NMS前:"
                     << raw_detections.size() << " → NMS后:" << nms_results.size()
                     << " | 过滤率:" << (raw_detections.size()>0
                        ? 100.0f*(raw_detections.size()-nms_results.size())/raw_detections.size() : 0)
                     << "% | NMS阈值:" << g_nms_threshold
                     << " | 模式:" << (g_cross_class_nms ? "跨类抑制(scratch↔chip, stain>0.55保护)" : "类内抑制");
        }
    }

    // 5. 拷贝结果到输出结构体
    int count = nms_results.size() > MAX_DETECT_NUM ? MAX_DETECT_NUM : nms_results.size();
    results->count = count;
    if (count > 0) {
        results->results = (object_detect_result*)malloc(count * sizeof(object_detect_result));
        if (!results->results) {
            printf("[YOLOv8] 分配结果内存失败\n");
            return -1;  /* OutputGuard自动释放 */
        }
        memcpy(results->results, nms_results.data(), count * sizeof(object_detect_result));
    } else {
        /* P0 M1修复: 无检测结果时显式置空, 避免调用方依赖memset的nullptr */
        results->results = nullptr;
    }

    outputGuard.dismiss();  /* 显式释放并标记已处理 */
    rknn_outputs_release(app_ctx->ctx, app_ctx->output_num, outputs);
    return 0;
}

int release_yolov8_model(rknn_app_context_t* app_ctx) {
    if (!app_ctx) return -1;

    // 释放输入属性
    if (app_ctx->input_attrs) {
        free(app_ctx->input_attrs);
        app_ctx->input_attrs = nullptr;
    }

    // 释放输出属性
    if (app_ctx->output_attrs) {
        free(app_ctx->output_attrs);
        app_ctx->output_attrs = nullptr;
    }

    // 销毁RKNN上下文
    if (app_ctx->ctx) {
        rknn_destroy(app_ctx->ctx);
        app_ctx->ctx = 0;
    }

    // 释放DMA缓冲
    if (app_ctx->img_dma_buf.dma_buf_virt_addr) {
#if defined(RV1106_1103)
        dma_buf_free(app_ctx->img_dma_buf.size,
                     &app_ctx->img_dma_buf.dma_buf_fd,
                     app_ctx->img_dma_buf.dma_buf_virt_addr);
#else
        free(app_ctx->img_dma_buf.dma_buf_virt_addr);
#endif
        memset(&app_ctx->img_dma_buf, 0, sizeof(dma_buf_t));
    }
    return 0;
}

void free_detect_results(object_detect_result_list* results) {
    if (!results) return;
    if (results->results) {
        free(results->results);
        results->results = nullptr;
    }
    results->count = 0;
}
