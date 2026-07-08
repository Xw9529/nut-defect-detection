/**
 * @file    test_inference.cpp
 * @brief   [白盒验证] RK端推理引擎单图离线验证工具
 * @usage   ./test_inference <模型路径> <测试图片路径> [结果输出路径]
 *          例: ./test_inference model/best_final_int8.rknn test.jpg ./output/
 *
 * 设计原则:
 *   - 100%复用正式流水线代码（RGA预处理→RKNN推理→DFL解码+NMS→阈值过滤）
 *   - 不修改任何业务逻辑/阈值/后处理算法
 *   - 输出足够的中间结果，用于定位"检测不准、分类错乱"的根本原因
 */

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <QImage>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QDateTime>

// 复用正式代码的核心模块
#include "yolov8.h"
#include "image_utils.h"
#include "rknn_app_context.h"
#include "utils/config_manager.h"

// 平台守卫
#ifdef __aarch64__
#include <im2d.h>
#include <rga/rga.h>
#endif

// ================================================================
// 辅助函数
// ================================================================

/** @brief 打印分隔线 */
static void printSeparator(const char* title) {
    printf("\n========================================\n");
    printf("  %s\n", title);
    printf("========================================\n");
}

/** @brief 打印模型元信息 */
static void printModelInfo(rknn_app_context_t* ctx, int numClasses) {
    printSeparator("1. 模型元信息");

    // 输入信息
    rknn_tensor_attr& in = ctx->input_attrs[0];
    int h, w, c;
    if (in.fmt == RKNN_TENSOR_NCHW) {
        c = in.dims[1]; h = in.dims[2]; w = in.dims[3];
    } else {
        h = in.dims[1]; w = in.dims[2]; c = in.dims[3];
    }
    const char* typeStr =
        in.type == RKNN_TENSOR_UINT8   ? "UINT8"  :
        in.type == RKNN_TENSOR_FLOAT32 ? "FLOAT32" :
        in.type == RKNN_TENSOR_INT8    ? "INT8"   : "UNKNOWN";
    const char* fmtStr =
        in.fmt == RKNN_TENSOR_NCHW ? "NCHW" : "NHWC";

    printf("  模型路径: (已加载)\n");
    printf("  输入尺寸: %d×%d×%d (%s)\n", w, h, c, fmtStr);
    printf("  输入类型: %s\n", typeStr);
    printf("  输出节点: %d 个\n", ctx->output_num);

    // 输出节点维度
    for (int i = 0; i < ctx->output_num; i++) {
        rknn_tensor_attr& out = ctx->output_attrs[i];
        printf("  输出[%d] dims: [", i);
        for (int d = 0; d < out.n_dims; d++) {
            printf("%d%s", out.dims[d], d < out.n_dims - 1 ? ", " : "");
        }
        printf("] fmt=%d\n", (int)out.fmt);
    }

    // 一致性校验1: 输出通道 ≠ 4+numClasses
    int expectedCh = 4 + numClasses;
    bool channelOk = true;
    for (int i = 0; i < ctx->output_num; i++) {
        rknn_tensor_attr& out = ctx->output_attrs[i];
        int lastDim  = out.dims[out.n_dims - 1];
        int prevDim  = out.dims[out.n_dims - 2];
        if (lastDim != expectedCh && prevDim != expectedCh
            && lastDim != (64 + numClasses)) {
            channelOk = false;
            printf("  \033[1;31m[ERROR] 输出[%d]通道数不匹配! 期望=%d(合并)或%d(分离), "
                   "实际末尾维度=%d/%d\033[0m\n",
                   i, expectedCh, 64 + numClasses, prevDim, lastDim);
        }
    }
    if (channelOk) {
        printf("  \033[1;32m[PASS] 输出通道数校验通过 (期望%d类)\033[0m\n", numClasses);
    }
}

/** @brief 打印类别映射表 */
static void printClassMapping(const char** classNames, int numClasses) {
    printSeparator("2. 类别映射表");
    printf("  class_id | 类别名称\n");
    printf("  ---------+----------\n");
    for (int i = 0; i < numClasses; i++) {
        printf("  %8d | %s\n", i, classNames ? classNames[i] : "unknown");
    }
}

/** @brief 打印检测结果详情 */
static void printDetectionResults(const object_detect_result_list& results) {
    printSeparator("3. 检测结果 (NMS后)");
    if (results.count == 0) {
        printf("  (无检测结果)\n");
        return;
    }
    printf("  共 %d 个检测框:\n", results.count);
    printf("  %3s | %6s | %6s | %6s | %6s | %8s | %8s | %s\n",
           "id", "x1", "y1", "x2", "y2", "cls_id", "conf", "cls_name");
    printf("  ----+--------+--------+--------+--------+----------+----------+-----\n");
    for (int i = 0; i < results.count; i++) {
        const object_detect_result& r = results.results[i];
        printf("  %3d | %6.0f | %6.0f | %6.0f | %6.0f | %8d | %8.4f | %s\n",
               i,
               r.box.left, r.box.top,
               r.box.right, r.box.bottom,
               r.class_id, r.score,
               r.name ? r.name : "?");
    }
}

// ================================================================
// 主程序入口
// ================================================================
int main(int argc, char* argv[]) {
    if (argc < 3) {
        fprintf(stderr, "用法: %s <模型路径> <测试图片路径> [输出目录]\n", argv[0]);
        fprintf(stderr, "示例: %s model/best_final_int8.rknn test/defect_01.jpg ./output/\n", argv[0]);
        return 1;
    }

    const char* modelPath  = argv[1];
    const char* imagePath  = argv[2];
    const char* outputDir  = (argc >= 4) ? argv[3] : "./test_output/";

    // 创建输出目录
    QDir().mkpath(outputDir);

    printf("\n╔══════════════════════════════════════╗\n");
    printf("║  RK端推理引擎 — 单图离线验证工具    ║\n");
    printf("║  模型: %-30s ║\n", QFileInfo(modelPath).fileName().toUtf8().constData());
    printf("║  图片: %-30s ║\n", QFileInfo(imagePath).fileName().toUtf8().constData());
    printf("╚══════════════════════════════════════╝\n");

    // ============================================================
    // 步骤1: 加载RKNN模型
    // ============================================================
    printSeparator("步骤1: 加载模型");
    rknn_app_context_t appCtx;
    memset(&appCtx, 0, sizeof(appCtx));

    int ret = init_yolov8_model(modelPath, &appCtx, 3);
    if (ret != 0) {
        fprintf(stderr, "\033[1;31m[FATAL] 模型加载失败, ret=%d\033[0m\n", ret);
        return 2;
    }
    printf("  [OK] 模型加载成功\n");

    // 初始化后处理
    static const int NUM_CLASSES = 3;
    static const char* CLASS_NAMES[] = {"scratch", "chip", "stain"};
    init_post_process(NUM_CLASSES, 0.45f, 0.45f, CLASS_NAMES);

    // 打印模型信息 + 类别映射
    printModelInfo(&appCtx, NUM_CLASSES);
    printClassMapping(CLASS_NAMES, NUM_CLASSES);

    // ============================================================
    // 步骤2: 加载测试图片 + 预处理
    // ============================================================
    printSeparator("步骤2: 图片预处理");
    QImage testImage(imagePath);
    if (testImage.isNull()) {
        fprintf(stderr, "\033[1;31m[FATAL] 无法加载图片: %s\033[0m\n", imagePath);
        release_yolov8_model(&appCtx);
        return 3;
    }
    printf("  原始图片: %d×%d, 格式=%d\n",
           testImage.width(), testImage.height(), (int)testImage.format());

    // 转换为RGB888
    QImage rgbImage = testImage.convertToFormat(QImage::Format_RGB888);
    printf("  转换后: %d×%d, depth=%d, bytes=%d\n",
           rgbImage.width(), rgbImage.height(), rgbImage.depth(), rgbImage.byteCount());

    // 分配输入buffer（640×640×3）
    static const int MODEL_W = 640, MODEL_H = 640, MODEL_C = 3;
    image_buffer_t inputBuf;
    memset(&inputBuf, 0, sizeof(inputBuf));
    inputBuf.width  = MODEL_W;
    inputBuf.height = MODEL_H;
    inputBuf.format = IMAGE_FORMAT_RGB_888;
    inputBuf.size   = MODEL_W * MODEL_H * MODEL_C;
    inputBuf.virt_addr = (uint8_t*)malloc(inputBuf.size);
    if (!inputBuf.virt_addr) {
        fprintf(stderr, "\033[1;31m[FATAL] malloc输入buffer失败\033[0m\n");
        release_yolov8_model(&appCtx);
        return 4;
    }
    memset(inputBuf.virt_addr, 114, inputBuf.size);  // 灰色填充

    // 构造源图buffer
    image_buffer_t srcBuf;
    memset(&srcBuf, 0, sizeof(srcBuf));
    srcBuf.virt_addr = rgbImage.bits();
    srcBuf.width     = rgbImage.width();
    srcBuf.height    = rgbImage.height();
    srcBuf.format    = IMAGE_FORMAT_RGB_888;
    srcBuf.size      = rgbImage.byteCount();
    srcBuf.fd        = -1;

    // 执行letterbox预处理（复用正式代码）
    printf("  执行letterbox预处理...\n");
    auto prep_t0 = QDateTime::currentMSecsSinceEpoch();

    /* 修复P1-2：禁止virt_addr强转为rga_buffer_handle_t（不透明句柄类型不可强转）。
     *   应使用importbuffer_virtualaddr()导入虚拟地址获取有效RGA句柄。
     *   若导入失败则回退到CPU letterbox。 */
#ifdef __aarch64__
    // ARM真机: RGA硬件加速letterbox
    {
        rga_buffer_handle_t srcHandle = importbuffer_virtualaddr(
            srcBuf.virt_addr, srcBuf.width * srcBuf.height * 3);
        if (srcHandle) {
            ret = letterbox_preprocess_from_rga(
                srcHandle, srcBuf.width, srcBuf.height,
                &inputBuf, MODEL_W, MODEL_H,
                114, nullptr, nullptr, nullptr);
            releasebuffer_handle(srcHandle);
        } else {
            printf("  [WARN] importbuffer_virtualaddr失败，回退CPU letterbox\n");
            ret = letterbox_preprocess(
                &srcBuf, &inputBuf, MODEL_W, MODEL_H,
                114, nullptr, nullptr, nullptr);
        }
    }
#else
    // x86: CPU letterbox (image_utils.cpp)
    ret = letterbox_preprocess(
        &srcBuf, &inputBuf, MODEL_W, MODEL_H,
        114, nullptr, nullptr, nullptr);
#endif

    auto prep_t1 = QDateTime::currentMSecsSinceEpoch();
    float prepMs = prep_t1 - prep_t0;

    if (ret != 0) {
        fprintf(stderr, "\033[1;31m[FATAL] 预处理失败, ret=%d\033[0m\n", ret);
        free(inputBuf.virt_addr);
        release_yolov8_model(&appCtx);
        return 5;
    }
    printf("  [OK] 预处理完成, 耗时=%.1fms\n", prepMs);

    // ============================================================
    // 步骤2.5: 保存预处理结果（关键可视化）
    // ============================================================
    QString preprocessedPath = QString(outputDir) + "/preprocessed_result.jpg";
    QImage preImg(inputBuf.virt_addr, MODEL_W, MODEL_H, QImage::Format_RGB888);
    preImg.save(preprocessedPath, "JPG", 95);
    printf("  [可视化] 预处理结果已保存: %s\n", preprocessedPath.toUtf8().constData());
    printf("    → 请人工检查: 1)是否拉伸变形 2)是否偏色 3)letterbox灰边是否正确 4)ROI是否生效\n");

    // ============================================================
    // 步骤3: RKNN推理
    // ============================================================
    printSeparator("步骤3: NPU推理");
    object_detect_result_list detResults;
    memset(&detResults, 0, sizeof(detResults));

    auto infer_t0 = QDateTime::currentMSecsSinceEpoch();
    ret = inference_yolov8_model(&appCtx, &inputBuf, &detResults);
    auto infer_t1 = QDateTime::currentMSecsSinceEpoch();
    float inferMs = infer_t1 - infer_t0;

    if (ret != 0) {
        fprintf(stderr, "\033[1;31m[FATAL] 推理失败, ret=%d\033[0m\n", ret);
        free(inputBuf.virt_addr);
        release_yolov8_model(&appCtx);
        return 6;
    }
    printf("  [OK] 推理完成, 耗时=%.1fms\n", inferMs);
    printf("  NMS前原始检出: %d 个候选框\n", detResults.count);

    // 一致性校验2: 输入格式校验
    {
        rknn_tensor_attr& in = appCtx.input_attrs[0];
        if (in.type == RKNN_TENSOR_FLOAT32) {
            printf("  \033[1;33m[WARN] 模型期望FLOAT32输入，当前送入UINT8原始像素\033[0m\n");
        } else {
            printf("  \033[1;32m[PASS] 输入格式一致 (UINT8→UINT8/INT8)\033[0m\n");
        }
    }

    // ============================================================
    // 步骤4: 打印检测结果
    // ============================================================
    printDetectionResults(detResults);

    // ============================================================
    // 步骤5: 汇总
    // ============================================================
    printSeparator("4. 耗时汇总");
    printf("  预处理: %.1f ms\n", prepMs);
    printf("  推  理: %.1f ms\n", inferMs);
    printf("  总  计: %.1f ms\n", prepMs + inferMs);
    printf("  输出文件:\n");
    printf("    %s/preprocessed_result.jpg\n", outputDir);

    // ============================================================
    // 清理
    // ============================================================
    free_detect_results(&detResults);
    free(inputBuf.virt_addr);
    deinit_post_process();
    release_yolov8_model(&appCtx);

    printf("\n[完成] 验证工具运行结束，返回码=0\n\n");
    return 0;
}
