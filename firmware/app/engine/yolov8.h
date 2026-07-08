#ifndef YOLOV8_H
#define YOLOV8_H

#include "rknn_app_context.h"
#include "image_utils.h"
#include <stdint.h>
#include <vector>

// 检测结果结构体
typedef struct {
    struct {
        float left;
        float top;
        float right;
        float bottom;
    } box;
    float score;
    int class_id;
    const char* name;
} object_detect_result;

// 检测结果列表
typedef struct {
    object_detect_result* results;
    int count;
} object_detect_result_list;

/**
 * @brief 后处理模块初始化（加载类别名称、阈值配置）
 * @param num_classes 类别数量
 * @param conf_threshold 置信度阈值
 * @param nms_threshold NMS阈值
 * @param class_names 类别名称数组
 */
void init_post_process(int num_classes, float conf_threshold, float nms_threshold, const char** class_names);

/**
 * @brief 分类别置信度阈值初始化（在 init_post_process 之后调用）
 * @param scratch 划痕类阈值 (class_id=0)
 * @param chip    崩边类阈值 (class_id=1)
 * @param stain   锈蚀类阈值 (class_id=2)
 * @note  未调用时，三类统一使用 init_post_process 传入的全局阈值
 * @note  [P0-Fault1-Fix] 内置[0,1]范围校验，超出时自动降级为安全默认值
 */
void init_per_class_thresholds(float scratch, float chip, float stain);

/**
 * @brief [BugFix-3] 设置跨类NMS开关
 * @param enable true=跨类抑制(低置信度框被任何高置信度框抑制, 默认)
 *               false=仅同类抑制(原行为, 保留不同类别共存可能)
 */
void set_cross_class_nms(bool enable);

/**
 * @brief 设置模型期望的输入张量类型（用于自动适配INT8/FLOAT32不匹配）
 * @param type 模型输入张量类型 (RKNN_TENSOR_UINT8 / RKNN_TENSOR_INT8 / RKNN_TENSOR_FLOAT32)
 * @note  在 RknnEngine::init() 中查询模型输入属性后调用，
 *        推理时将自动匹配输入类型，避免类型不匹配导致的推理失效
 */
void set_model_input_type(rknn_tensor_type type);

/**
 * @brief 设置模型期望的输入张量数据布局（NCHW 或 NHWC）
 * @param fmt 模型输入张量布局 (RKNN_TENSOR_NCHW / RKNN_TENSOR_NHWC)
 * @note  在 RknnEngine::init() 中通过 rknn_query 读取模型实际布局后调用，
 *        推理时使用模型实际布局替代硬编码 NHWC，确保数据布局匹配。
 *        同时保留配置项 Model/InputLayoutOverride 作为手动覆写入口。
 */
void set_model_input_fmt(rknn_tensor_format fmt);

/**
 * @brief [P0-Fault1-Fix + Fix R2] 启动时模型完整性校验
 *
 *   单次 rknn_init 完成三项校验: 输出类别数 + 归一化参数兼容性 + 输入类型。
 *   归一化参数从 system_config.ini [Model] NormalizeMean/Std 自动读取。
 *
 * @param model_path          RKNN模型文件路径
 * @param expected_num_classes 期望的类别数（通常为3：scratch/chip/stain）
 * @return 0=全部通过,
 *         -1=rknn_init/rknn_query硬件级失败（模型损坏/路径错误/驱动异常）,
 *         -2=类别数不匹配,
 *         -3=归一化参数与模型输入类型不兼容（FLOAT32+非identity归一化）,
 *         -5=类别数+归一化均不匹配
 * @note  仅在ARM64平台有效（需RKNN SDK支持），x86/Mock模式直接返回0
 */
int validate_rknn_model_classes(const char* model_path, int expected_num_classes);

/**
 * @brief 后处理资源释放
 */
void deinit_post_process();

/**
 * @brief 初始化YOLOv8模型
 * @param model_path RKNN模型文件路径
 * @param app_ctx 应用上下文指针
 * @param npu_core_num NPU核心数：0-自动，1-单核NPU0，2-单核NPU1，3-三核
 * @return 0成功，负数失败
 */
int init_yolov8_model(const char* model_path, rknn_app_context_t* app_ctx, int npu_core_num = 3);

/**
 * @brief 执行YOLOv8推理
 * @param app_ctx 应用上下文指针
 * @param img 预处理后的输入图像
 * @param results 输出检测结果列表（需调用者手动调用free_detect_results释放内存）
 * @return 0成功，负数失败
 */
int inference_yolov8_model(rknn_app_context_t* app_ctx, image_buffer_t* img, object_detect_result_list* results);

/**
 * @brief 释放YOLOv8模型资源
 * @param app_ctx 应用上下文指针
 * @return 0成功，负数失败
 */
int release_yolov8_model(rknn_app_context_t* app_ctx);

/**
 * @brief 释放检测结果内存
 * @param results 检测结果列表指针
 */
void free_detect_results(object_detect_result_list* results);

/**
 * @brief [CRITICAL-2 Fix] 设置NPU推理超时阈值（毫秒）
 * @param timeout_ms 超时阈值，默认500ms，范围[100, 5000]
 * @note  在RknnEngine::init()中调用，从配置文件Model/NpuInferTimeoutMs读取
 *        inference_yolov8_model内部通过异步线程+超时等待实现rknn_run挂死保护
 */
void set_npu_infer_timeout_ms(int timeout_ms);

/**
 * @brief [CRITICAL-2 Fix] 获取累计NPU推理超时次数（跨帧）
 * @return 自上次清零以来的超时次数
 * @note  RknnEngine::inferRaw()在NPU上下文重置后调用此函数清零
 */
int  get_npu_timeout_count();
void reset_npu_timeout_count();
// [Fix C-1] NPU上下文stale标志: 超时detach后阻止同ctx重试
bool is_npu_ctx_stale();
void clear_npu_ctx_stale();

#endif // YOLOV8_H