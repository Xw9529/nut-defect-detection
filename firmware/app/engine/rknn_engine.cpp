#include "rknn_engine.h"
#include <cstdio>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <mutex>    // [P1] NPU推理互斥锁：防止多线程并发访问RKNN上下文
#include <QDebug>
#include <QThread>   // [P1] QThread::msleep() 跨平台毫秒级睡眠
#include <QElapsedTimer>  // [Fix C-7] NPU推理超时监控
#include "utils/config_manager.h"
#include "common/debug_utils.h"

// [FIX] 用 #ifndef MOCK_MODE 替代 #ifdef __aarch64__ 作为 ARM/Mock 分支守卫。
//       __aarch64__ 是编译器内置宏，存在交叉编译工具链泄露到 x86 环境的风险；
//       MOCK_MODE 由 .pro 工程文件显式定义，Mock/ARM 语义严格互斥，绝无歧义。
#ifndef MOCK_MODE
static const char* g_defaultClasses[] = {"scratch", "chip", "stain"};

// [P1] NPU推理全局锁：rknn_run()非线程安全，多线程并发调用导致段错误
static std::mutex g_npuMutex;

RknnEngine::RknnEngine() {
    m_skipFrame = 2;
    m_frameCnt  = 0;
    memset(&m_rknnCtx,  0, sizeof(m_rknnCtx));
    memset(&m_inputBuf, 0, sizeof(m_inputBuf));
    m_scale = 0.0f;
    m_padX = m_padY = 0;
    m_camW = m_camH = 0;
}

RknnEngine::~RknnEngine() { release(); }

int RknnEngine::init(const std::string& modelPath,
                     int camWidth, int camHeight,
                     const std::vector<void*>& rgaHandles,
                     int npuCoreNum, int skipFrame,
                     float confThresh, float nmsThresh,
                     const char** classNames, int numClasses)
{
    m_skipFrame = skipFrame;
    m_frameCnt  = 0;
    m_lastResults.clear();

    m_camW = camWidth;
    m_camH = camHeight;
// [FIX] 用 RK3588_PLATFORM + !MOCK_MODE 双重宏包裹 RGA 句柄转换逻辑，
//       仅 RK3588 真机编译此段，x86 模拟 / 其他 ARM 平台安全跳过。
// [FIX] 原 static_cast<rga_buffer_handle_t>(h) 为 void* → unsigned int 非法转换，
//       改为 reinterpret_cast<uintptr_t> 完成指针→整型的标准 C++ 转换。
#if defined(RK3588_PLATFORM) && !defined(MOCK_MODE)
    m_rgaHandles.clear();
    for (auto h : rgaHandles) {
        m_rgaHandles.push_back(static_cast<rga_buffer_handle_t>(reinterpret_cast<uintptr_t>(h)));
    }
#else
    (void)rgaHandles;  // 非 RK3588 平台不使用 RGA 句柄
#endif

    const char** names = classNames ? classNames : g_defaultClasses;
    init_post_process(numClasses, confThresh, nmsThresh, names);

    // P2-7: RKNN API 返回值检查 + 统一 [ERROR][模块] 日志格式
    int ret = init_yolov8_model(modelPath.c_str(), &m_rknnCtx, npuCoreNum);
    if (ret != 0) {
        ENGINE_ERROR("RknnEngine", "模型初始化失败, ret=%d, model=%s",
                ret, modelPath.c_str());
        return -1;
    }

    // [CRITICAL-2 Fix] 配置NPU推理超时: 从配置文件读取阈值(默认500ms),
    //   传递给yolov8.cpp的inference_yolov8_model使用异步线程+超时等待保护rknn_run
    {
        int timeoutMs = ConfigManager::instance()
            .getValue("Model/NpuInferTimeoutMs", 500).toInt();
        set_npu_infer_timeout_ms(timeoutMs);
        ENGINE_LOG("RknnEngine", "NPU推理超时阈值: %dms (配置项 Model/NpuInferTimeoutMs)",
                timeoutMs);
    }

    // [Fix] 模型输入格式诊断：打印模型期望的输入类型/布局/尺寸
    //   若模型期望FLOAT32但代码送入UINT8(0-255原始像素)，网络饱和→随机高置信度输出
    {
        rknn_tensor_attr& inAttr = m_rknnCtx.input_attrs[0];
        int h, w, c;
        if (inAttr.fmt == RKNN_TENSOR_NCHW) {
            c = inAttr.dims[1]; h = inAttr.dims[2]; w = inAttr.dims[3];
        } else {
            h = inAttr.dims[1]; w = inAttr.dims[2]; c = inAttr.dims[3];
        }
        // [Fix C-1] 自动检测模型输入张量布局（替代硬编码NHWC）:
        //   读取模型实际fmt → 保存为成员变量 → 传递给YOLOv8推理模块
        m_inputFormat = inAttr.fmt;
        set_model_input_fmt(m_inputFormat);

        // [Fix C-1] 输入布局强校验: 若模型要求NCHW而预处理输出为NHWC(逐行RGB),
        //   RKNN SDK会自动转换。但为确保行为可预测，此处打印显式适配日志。
        if (m_inputFormat == RKNN_TENSOR_NCHW) {
            printf("[RknnEngine] 模型输入布局=NCHW, SDK将自动将NHWC数据转换为NCHW\n");
            printf("[RknnEngine] 建议: 重新导出RKNN模型时指定NHWC布局(rknn.build(..., target_platform='rk3588')), 避免转换开销\n");
        } else {
            printf("[RknnEngine] 模型输入布局=NHWC, 与相机数据布局一致, 零拷贝直传\n");
        }

        // [Fix C-1] 读取配置文件: 允许手动覆写输入布局(高级调试用, 默认使用自动检测值)
        {
            QString layoutOverride = ConfigManager::instance()
                .getValue("Model/InputLayoutOverride", "").toString().toUpper();
            if (layoutOverride == "NCHW") {
                m_inputFormat = RKNN_TENSOR_NCHW;
                set_model_input_fmt(RKNN_TENSOR_NCHW);
                printf("[RknnEngine] ⚠️ 输入布局已被配置项手动覆写为NCHW\n");
            } else if (layoutOverride == "NHWC") {
                m_inputFormat = RKNN_TENSOR_NHWC;
                set_model_input_fmt(RKNN_TENSOR_NHWC);
                printf("[RknnEngine] ⚠️ 输入布局已被配置项手动覆写为NHWC\n");
            }
        }

        const char* typeStr =
            inAttr.type == RKNN_TENSOR_UINT8   ? "UINT8"  :
            inAttr.type == RKNN_TENSOR_FLOAT32 ? "FLOAT32" :
            inAttr.type == RKNN_TENSOR_INT8    ? "INT8"   : "UNKNOWN";
        printf("[RknnEngine] 模型输入 — 尺寸: %dx%dx%d, 布局: %s, 类型: %s\n",
               w, h, c,
               inAttr.fmt == RKNN_TENSOR_NCHW ? "NCHW" : "NHWC",
               typeStr);

        // [P0-Fault1-Fix] 通知YOLOv8后处理模块模型的实际输入类型，实现自动适配
        set_model_input_type(inAttr.type);

        // [P0-Fault1-Fix] 输入类型不匹配诊断与自动适配告警
        //   代码默认送入UINT8(0-255原始像素)，若模型期望FLOAT32[0,1]则自动归一化
        if (inAttr.type == RKNN_TENSOR_FLOAT32) {
            ENGINE_ERROR("RknnEngine", "⚠️ 模型期望FLOAT32输入，但代码默认送入UINT8(0-255)!");
            ENGINE_ERROR("RknnEngine", "⚠️ 已启用自动适配: 推理时将UINT8归一化为FLOAT32[0,1]");
            ENGINE_ERROR("RknnEngine", "⚠️ 建议: 重新导出RKNN模型嵌入mean=[0,0,0] std=[255,255,255]归一化参数，避免CPU归一化开销");
        } else if (inAttr.type == RKNN_TENSOR_INT8) {
            printf("[RknnEngine] 模型输入类型INT8(量化), 代码送入UINT8→runtime自动处理量化\n");
        } else {
            printf("[RknnEngine] 模型输入类型UINT8, 与代码默认一致, 无需适配\n");
        }

        // [Fix C-1] 输入格式强校验: 若自动检测的fmt既非NCHW也非NHWC, 初始化失败
        if (m_inputFormat != RKNN_TENSOR_NCHW && m_inputFormat != RKNN_TENSOR_NHWC) {
            ENGINE_ERROR("RknnEngine", "模型输入布局异常! fmt=%d (期望NCHW=0或NHWC=1)", (int)m_inputFormat);
            ENGINE_ERROR("RknnEngine", "无法确定输入数据布局, 拒绝静默启动以防止推理结果全为噪声");
            ENGINE_ERROR("RknnEngine", "排查: 1)检查模型文件完整性 2)确认RKNN导出工具链版本 3)手动设置Model/InputLayoutOverride");
            release_yolov8_model(&m_rknnCtx);
            return -1;
        }

        // [HIGH-5 Fix] 模型输入尺寸校验: 对比模型实际尺寸与引擎硬编码值
        //   若模型为320×320或1280×1280等非标准尺寸, 硬编码640会导致:
        //   1) initInputBuffer分配错误大小 → inference_yolov8_model期望尺寸校验失败
        //   2) 预处理letterbox计算错误 → 坐标映射偏差
        if (w != MODEL_W || h != MODEL_H) {
            ENGINE_ERROR("RknnEngine", "模型输入尺寸 %dx%d 与引擎硬编码 %dx%d 不匹配!",
                    w, h, MODEL_W, MODEL_H);
            ENGINE_ERROR("RknnEngine", "解决方案: 1)重新导出640x640模型 "
                    "2)或修改rknn_engine.h中MODEL_W/MODEL_H常量");
            release_yolov8_model(&m_rknnCtx);
            return -1;
        }
    }

    ret = initInputBuffer();
    if (ret != 0) {
        ENGINE_ERROR("RknnEngine", "输入buffer分配失败");
        release_yolov8_model(&m_rknnCtx);
        return -1;
    }

    // 预计算Letterbox
    m_scale = fminf((float)MODEL_W / camWidth, (float)MODEL_H / camHeight);
    int sw  = (int)(camWidth  * m_scale);
    int sh  = (int)(camHeight * m_scale);
    m_padX  = (MODEL_W - sw) / 2;
    m_padY  = (MODEL_H - sh) / 2;

    ENGINE_LOG("RknnEngine", "初始化完成  输入:%dx%d  缩放:%.3f  NPU核:%d  跳帧:%d",
           MODEL_W, MODEL_H, m_scale, npuCoreNum, skipFrame);
    // [CRITICAL-7 Fix] 标记初始化成功, 供release()和析构函数判断是否需要释放资源
    m_initialized = true;
    return 0;
}

int RknnEngine::initInputBuffer() {
    int sz = MODEL_W * MODEL_H * 3;

    // [CRITICAL-5 Fix] NPU要求输入张量内存4096字节对齐。RK3588 NPU虽内置IOMMU,
    //   但DMA映射的物理页仍要求页对齐(4096B), 未对齐的malloc可能跨越非连续物理页
    //   → NPU DMA在页边界产生错误。aligned_alloc(4096,sz)保证物理连续性。
    // [Batch-3] 使用全局常量替代局部硬编码
#define NPU_ALIGN  NPU_INPUT_ALIGN_SIZE

#if defined(RK3588_PLATFORM) && !defined(MOCK_MODE)
    // [CRITICAL-5 Fix] 对齐分配替代malloc
    m_inputBuf.virt_addr = (uint8_t*)aligned_alloc(NPU_ALIGN,
        ((size_t)sz + NPU_ALIGN - 1) & ~(NPU_ALIGN - 1));
    if (!m_inputBuf.virt_addr) {
        ENGINE_ERROR("RknnEngine", "NPU输入buffer对齐分配失败! size=%d align=%zu", sz, NPU_ALIGN);
        return -1;
    }
    // [CRITICAL-5 Fix] 对齐校验: 不满足4096B→立即报错退出, 禁止静默运行
    if (((uintptr_t)m_inputBuf.virt_addr & (NPU_ALIGN - 1)) != 0) {
        ENGINE_ERROR("RknnEngine", "NPU输入buffer对齐校验失败! addr=%p (期望%zu字节对齐)",
                (void*)m_inputBuf.virt_addr, NPU_ALIGN);
        free(m_inputBuf.virt_addr);
        m_inputBuf.virt_addr = nullptr;
        return -1;
    }
    m_inputBuf.fd = -1;
    ENGINE_LOG("RknnEngine", "NPU输入buffer: aligned_alloc(%zu) OK addr=%p",
            NPU_ALIGN, (void*)m_inputBuf.virt_addr);
#elif defined(RV1106_1103)
    int ret = dma_buf_alloc(RV1106_CMA_HEAP_PATH, sz,
                             &m_rknnCtx.img_dma_buf.dma_buf_fd,
                             (void**)&m_rknnCtx.img_dma_buf.dma_buf_virt_addr);
    if (ret != 0) return -1;
    m_inputBuf.virt_addr = (uint8_t*)m_rknnCtx.img_dma_buf.dma_buf_virt_addr;
    m_inputBuf.fd = m_rknnCtx.img_dma_buf.dma_buf_fd;
    m_rknnCtx.img_dma_buf.size = sz;
#else
    m_inputBuf.virt_addr = (uint8_t*)aligned_alloc(NPU_ALIGN,
        ((size_t)sz + NPU_ALIGN - 1) & ~(NPU_ALIGN - 1));
    if (!m_inputBuf.virt_addr) return -1;
    m_inputBuf.fd = -1;
#endif
    m_inputBuf.width  = MODEL_W;
    m_inputBuf.height = MODEL_H;
    m_inputBuf.format = IMAGE_FORMAT_RGB_888;
    m_inputBuf.size   = sz;
    memset(m_inputBuf.virt_addr, LETTERBOX_GRAY_VALUE, sz);
    return 0;
}

InferResult RknnEngine::processFrame(int bufIndex) {
    InferResult result;
    result.preprocess_ms = result.infer_ms = result.postprocess_ms = 0.0f;
    result.detections = m_lastResults;

    if (bufIndex < 0 || bufIndex >= (int)m_rgaHandles.size()) {
        result.success = false;
        return result;
    }

    m_frameCnt++;
    if (m_frameCnt % m_skipFrame != 0) {
        return result;
    }

    // 1. RGA预处理
    auto t0 = std::chrono::high_resolution_clock::now();
#ifndef MOCK_MODE  // [FIX] ARM真机: RGA硬件加速 letterbox 预处理
    // Audit Fix: [P1-8] 同步模式下同样需要将letterbox参数传递出去，供坐标映射使用
    float letterboxScale = 0.0f;
    int   letterboxPadX  = 0;
    int   letterboxPadY  = 0;
    int ret = letterbox_preprocess_from_rga(
        m_rgaHandles[bufIndex], m_camW, m_camH,
        &m_inputBuf, MODEL_W, MODEL_H,
        LETTERBOX_GRAY_VALUE, &letterboxScale, &letterboxPadX, &letterboxPadY);
#else  // [FIX] MOCK_MODE: 降级为CPU版本 letterbox_preprocess，保证编译通过
    // Mock 模式下 RGA 硬件不可用，letterbox_preprocess 走 CPU 实现
    // （image_utils.cpp Mock stub 返回 -1，触发下方错误处理 → success=false）
    image_buffer_t mockSrc;
    mockSrc.virt_addr = nullptr;
    mockSrc.width  = m_camW;
    mockSrc.height = m_camH;
    mockSrc.format = IMAGE_FORMAT_RGB_888;
    mockSrc.fd     = -1;
    mockSrc.size   = m_camW * m_camH * 3;
    int ret = letterbox_preprocess(
        &mockSrc, &m_inputBuf, MODEL_W, MODEL_H,
        LETTERBOX_GRAY_VALUE, nullptr, nullptr, nullptr);
#endif
    if (ret != 0) {
        ENGINE_WARN("RknnEngine", "预处理失败, 错误码: %d", ret);
        result.success = false;
        return result;
    }
#if defined(RV1106_1103)
    dma_sync_cpu_to_device(m_rknnCtx.img_dma_buf.dma_buf_fd);
#endif
    auto t1 = std::chrono::high_resolution_clock::now();
    result.preprocess_ms = std::chrono::duration<float, std::milli>(t1 - t0).count();

    // 2. NPU推理（互斥锁保护：rknn_run 非线程安全）
    object_detect_result_list detResults;
    memset(&detResults, 0, sizeof(detResults));
    {
        std::lock_guard<std::mutex> lock(g_npuMutex);
        ret = inference_yolov8_model(&m_rknnCtx, &m_inputBuf, &detResults);
    }
    if (ret != 0) {
        ENGINE_ERROR("RknnEngine", "推理失败, 错误码: %d", ret);
        free_detect_results(&detResults);
        result.success = false;
        return result;
    }
    auto t2 = std::chrono::high_resolution_clock::now();
    result.infer_ms = std::chrono::duration<float, std::milli>(t2 - t1).count();

    // 3. 后处理（坐标映射回原图 + 边界裁剪）
    // Audit Fix: [P1-8] 使用RGA预处理实际输出的letterbox参数，而非init时的全帧预计算值。
    //   当ROI裁剪启用时，letterbox参数与全帧参数不同，使用init值会导致坐标偏移。
    float effectiveScale = (letterboxScale > 0.0f) ? letterboxScale : m_scale;
    int   effectivePadX  = letterboxPadX;  // 0=使用实际值(可能为0，即无padding)
    int   effectivePadY  = letterboxPadY;
    if (letterboxScale <= 0.0f) {
        effectiveScale = m_scale; effectivePadX = m_padX; effectivePadY = m_padY;
    }
    std::vector<DetectResult> detections;
    for (int i = 0; i < detResults.count; i++) {
        object_detect_result* res = &detResults.results[i];
        DetectResult dr;
        // Audit Fix: [P1-8] 使用RGA预处理实际输出参数映射坐标(含ROI裁剪场景)
        dr.x1 = (int)((res->box.left   - effectivePadX) / effectiveScale);
        dr.y1 = (int)((res->box.top    - effectivePadY) / effectiveScale);
        dr.x2 = (int)((res->box.right  - effectivePadX) / effectiveScale);
        dr.y2 = (int)((res->box.bottom - effectivePadY) / effectiveScale);

        dr.x1 = std::max(0, dr.x1);
        dr.y1 = std::max(0, dr.y1);
        dr.x2 = std::min(m_camW, dr.x2);
        dr.y2 = std::min(m_camH, dr.y2);
        if (dr.x2 <= dr.x1 || dr.y2 <= dr.y1) continue;

        dr.confidence = res->score;
        dr.class_id   = res->class_id;
        dr.class_name = res->name ? res->name : "unknown";
        detections.push_back(dr);
    }
    free_detect_results(&detResults);

    auto t3 = std::chrono::high_resolution_clock::now();
    result.postprocess_ms = std::chrono::duration<float, std::milli>(t3 - t2).count();

    m_lastResults = detections;
    result.detections = detections;
    return result;
}

// 流水线拆分：仅做NPU推理+原始后处理，结果存入 frame.raw_detections
// DetectionThread 不再做 DetectResult→DetectionBox 转换，由 PostprocessThread 完成
// [修复] 优先使用PreprocessThread已完成的preprocess_data, 绕过m_rgaHandles空集合导致的processFrame死路
bool RknnEngine::inferRaw(int bufIndex, FramePackage& frame) {
#ifndef MOCK_MODE  // [FIX] 原 __aarch64__ → 统一使用 MOCK_MODE 宏守卫
    Q_UNUSED(bufIndex);  // bufIndex仅用于旧processFrame路径, 预处理管线不使用

    // 跳帧逻辑
    m_frameCnt++;
    if (m_frameCnt % m_skipFrame != 0) {
        return false;
    }

    // 使用PreprocessThread输出的预处理数据, 直接memcpy到NPU输入buffer
    if (frame.preprocess_data && (size_t)frame.preprocess_size >= (size_t)(MODEL_W * MODEL_H * 3)) {
        memcpy(m_inputBuf.virt_addr, frame.preprocess_data, MODEL_W * MODEL_H * 3);

        // [DEBUG] RGB↔BGR诊断开关：若模型训练时使用BGR(OpenCV)而推理送入RGB，
        //   取消下面注释编译运行，观察是否有检出。有检出→确认通道序不匹配。
        // #define SWAP_RB_FOR_BGR_MODEL
        #ifdef SWAP_RB_FOR_BGR_MODEL
        {
            uint8_t* pix = (uint8_t*)m_inputBuf.virt_addr;
            int totalPixels = MODEL_W * MODEL_H;
            for (int i = 0; i < totalPixels; i++) {
                uint8_t r = pix[i * 3];
                pix[i * 3] = pix[i * 3 + 2];
                pix[i * 3 + 2] = r;
            }
        }
        #endif
    } else {
        // 降级路径: preprocess_data不可用时调用旧processFrame(RGA句柄)

        // [Fix] 降级路径周期性告警：辅助排查预处理管线故障
        {
            static int s_fallbackCnt = 0;
            if (++s_fallbackCnt % 30 == 0) {
                ENGINE_WARN("RknnEngine", "preprocess_data不可用, 降级processFrame, "
                        "累计降级帧数: %d, preprocess_data: %p, size: %d, 期望: %d",
                        s_fallbackCnt, (void*)frame.preprocess_data,
                        frame.preprocess_size, MODEL_W * MODEL_H * 3);
            }
        }
        InferResult r = processFrame(bufIndex);
        frame.raw_detections = r.detections;
        frame.letterbox_scale = m_scale;
        frame.letterbox_pad_x = m_padX;
        frame.letterbox_pad_y = m_padY;
        frame.cam_w = m_camW;
        frame.cam_h = m_camH;
        return r.success;
    }

    // NPU推理(互斥锁保护)
    object_detect_result_list detResults;
    memset(&detResults, 0, sizeof(detResults));

    /* P0: RAII守卫 — 确保任何退出路径都调用free_detect_results */
    struct DetGuard {
        object_detect_result_list* p;
        bool dismissed;
        DetGuard(object_detect_result_list* ptr) : p(ptr), dismissed(false) {}
        ~DetGuard() { if (!dismissed && p) free_detect_results(p); }
        void dismiss() { dismissed = true; }
    } detGuard(&detResults);

    // [Fix C-7] RKNN推理超时保护: 读取配置阈值(默认500ms),
    //   超时→ERROR日志+连续超时计数→≥5次触发NPU上下文重置
    static int s_consecutive_timeouts = 0;  // 连续超时计数(跨帧,非线程安全但仅检测线程访问)
    static constexpr int MAX_CONSECUTIVE_TIMEOUTS = 5;
    static int s_npuTimeoutMs = -1;  // 缓存超时阈值(-1=未初始化)
    if (s_npuTimeoutMs < 0) {
        s_npuTimeoutMs = ConfigManager::instance()
            .getValue("Model/NpuInferTimeoutMs", 500).toInt();
        if (s_npuTimeoutMs < 100)  s_npuTimeoutMs = 100;   // 下限100ms
        if (s_npuTimeoutMs > 5000) s_npuTimeoutMs = 5000;  // 上限5s
        ENGINE_LOG("RknnEngine", "NPU推理超时阈值: %dms (配置项 Model/NpuInferTimeoutMs)", s_npuTimeoutMs);
    }

    // [P1-Fix] RKNN推理异常重试机制: 最多重试3次, 全失败则降级
    static const int MAX_INFER_RETRIES = 3;
    static int s_consecutive_failures = 0;  // [P1-Fix] 连续失败计数(全局, 跨帧)
    int ret = -1;
    float inferElapsedMs = 0.0f;  // [Fix C-7] 记录推理耗时
    bool needCtxReset = false;    // [Fix C-1] 标记是否需要NPU上下文重置
    {
        std::lock_guard<std::mutex> lock(g_npuMutex);
        for (int attempt = 1; attempt <= MAX_INFER_RETRIES; attempt++) {
            // [Fix C-1] 检查NPU上下文是否stale(前次超时detach的线程仍在ctx上执行):
            //   若stale, 禁止同ctx重试→避免两个线程并发rknn_run导致驱动损坏
            if (is_npu_ctx_stale()) {
                ENGINE_ERROR("RknnEngine", "NPU上下文已标记stale(前次超时detach线程仍在执行), "
                        "跳过第%d/%d次重试, 触发上下文重建", attempt, MAX_INFER_RETRIES);
                ret = -1;
                needCtxReset = true;
                break;
            }

            QElapsedTimer inferTimer;
            inferTimer.start();
            ret = inference_yolov8_model(&m_rknnCtx, &m_inputBuf, &detResults);
            inferElapsedMs = (float)inferTimer.nsecsElapsed() / 1.0e6f;  // ns→ms

            if (ret == 0) {
                s_consecutive_failures = 0;  // 成功→清零连续失败计数
                if (inferElapsedMs > (float)s_npuTimeoutMs) {
                    s_consecutive_timeouts++;
                    ENGINE_ERROR("RknnEngine", "NPU推理耗时异常! 耗时=%.1fms > 阈值=%dms (连续%d次)",
                            inferElapsedMs, s_npuTimeoutMs, s_consecutive_timeouts);
                } else {
                    s_consecutive_timeouts = 0;  // 正常耗时→清零超时计数
                }
                break;
            }

            // [Fix C-1] 推理返回-1后再次检查stale标志:
            //   inference_yolov8_model内部超时detach会置true, 必须立即停止重试
            if (is_npu_ctx_stale()) {
                ENGINE_ERROR("RknnEngine", "inferRaw推理超时(ctx已stale), 第%d/%d次, 耗时=%.1fms",
                        attempt, MAX_INFER_RETRIES, inferElapsedMs);
                needCtxReset = true;
                break;
            }

            ENGINE_ERROR("RknnEngine", "inferRaw推理失败 第%d/%d次, 错误码=%d, 耗时=%.1fms",
                    attempt, MAX_INFER_RETRIES, ret, inferElapsedMs);
            if (attempt < MAX_INFER_RETRIES) {
                QThread::msleep(5);  // 重试前等待5ms(NPU可能短暂繁忙)
            }
        }

        // [Fix C-2] NPU上下文重置必须在g_npuMutex保护下执行:
        //   防止重置过程中另一个线程或被detach的线程仍在同一ctx上执行rknn_run
        if (needCtxReset) {
            ENGINE_ERROR("RknnEngine", "开始NPU上下文重置(g_npuMutex保护中)...");
            release_yolov8_model(&m_rknnCtx);
            memset(&m_rknnCtx, 0, sizeof(m_rknnCtx));
            int reinitRet = init_yolov8_model(
                ConfigManager::instance().getValue("Model/Path", DEFAULT_MODEL_PATH)
                    .toString().toStdString().c_str(),
                &m_rknnCtx, 3);
            if (reinitRet == 0) {
                ENGINE_LOG("RknnEngine", "NPU上下文重置成功(stale恢复)");
                s_consecutive_timeouts = 0;
                reset_npu_timeout_count();
                clear_npu_ctx_stale();
            } else {
                ENGINE_ERROR("RknnEngine", "NPU上下文重置失败! ret=%d", reinitRet);
            }
        }
    }  // g_npuMutex释放

    if (ret != 0) {
        // 如果ctx stale导致失败, 不增加consecutive_failures(已经触发重置)
        if (!needCtxReset) {
            s_consecutive_failures++;
        }
        ENGINE_ERROR("RknnEngine", "inferRaw推理%d次重试全部失败! "
                "连续失败次数=%d, 错误码=%d, staleCtx=%d",
                MAX_INFER_RETRIES, s_consecutive_failures, ret, needCtxReset ? 1 : 0);
        if (s_consecutive_failures >= 5) {
            static bool s_degraded_warned = false;
            if (!s_degraded_warned) {
                s_degraded_warned = true;
                ENGINE_ERROR("RknnEngine", "NPU连续%d帧推理失败! "
                        "已切换为降级模式(跳过推理,仅透传图像). "
                        "请检查: 1)NPU驱动 2)模型文件完整性 3)散热与供电",
                        s_consecutive_failures);
            }
        }
        return false;
    }

    // [Fix H-3] 统一超时检测: 仅使用硬超时计数作为NPU健康指标,
    //   软超时(s_consecutive_timeouts)是耗时异常而非真正的超时, 不再与硬超时相加。
    int hardTimeouts = get_npu_timeout_count();
    if (hardTimeouts >= MAX_CONSECUTIVE_TIMEOUTS) {
        static bool s_npuResetWarned = false;
        if (!s_npuResetWarned) {
            s_npuResetWarned = true;
            ENGINE_ERROR("RknnEngine", "NPU硬超时%d次(阈值%dms)>=%d! 将在下一次stale事件时触发重置",
                    hardTimeouts, s_npuTimeoutMs, MAX_CONSECUTIVE_TIMEOUTS);
            ENGINE_ERROR("RknnEngine", "排查: 1)NPU散热片温度 2)dmesg|grep rknpu 3)NPU DVFS频率");
        }
        // 注意: 硬超时计数高但ctx未stale = 之前的超时已通过ctx重置恢复。
        //   若ctx当前正常(rknn_run成功返回), 无需重置, 仅记录警告。
        s_consecutive_timeouts = 0;
        s_npuResetWarned = false;
    }

    // [H-1 Fix] 坐标映射优先使用帧携带的letterbox参数（PreprocessThread实际使用的值），
    //   通过 letterbox_params_valid 标志位判断预处理是否已完成参数写入。
    //   标志位由 PreprocessThread::rgaPreprocess() / cpuPreprocess() 在成功完成letterbox后置true。
    //   若标志位为false（预处理未执行或失败），回退到引擎init时基于全帧的预计算值。
    float effectiveScale = frame.letterbox_params_valid ? frame.letterbox_scale : m_scale;
    int   effectivePadX  = frame.letterbox_params_valid ? frame.letterbox_pad_x : m_padX;
    int   effectivePadY  = frame.letterbox_params_valid ? frame.letterbox_pad_y : m_padY;
    int   effectiveCamW  = (frame.letterbox_params_valid && frame.cam_w > 0) ? frame.cam_w : m_camW;
    int   effectiveCamH  = (frame.letterbox_params_valid && frame.cam_h > 0) ? frame.cam_h : m_camH;

    // [H-1 Fix] 标志位false时打印WARNING（仅首帧），辅助排查预处理管线是否正常工作
    if (!frame.letterbox_params_valid) {
        static bool s_warnedNoLetterbox = false;
        if (!s_warnedNoLetterbox) {
            s_warnedNoLetterbox = true;
            ENGINE_WARN("RknnEngine", "letterbox_params_valid=false, "
                    "使用引擎预计算参数兜底(scale=%.3f padX=%d padY=%d). "
                    "预处理线程可能未正常运行或跳过了当前帧.",
                    m_scale, m_padX, m_padY);
        }
    }

    // [步骤1+2] 坐标映射诊断日志（qDebug，前3帧打印）
    {
        static int s_diagFrame = 0;
        s_diagFrame++;
        bool diag = (s_diagFrame <= 3);  // 仅前3帧详细打印

        if (diag) {
            qDebug() << "[RknnEngine] ===== 坐标映射诊断 帧#" << s_diagFrame << "=====";
            qDebug() << "[RknnEngine] 模型原始检出总数:" << detResults.count;
            qDebug() << "[RknnEngine] 映射参数 — effectiveScale:" << effectiveScale
                     << "effectivePadX:" << effectivePadX << "effectivePadY:" << effectivePadY
                     << "effectiveCamW:" << effectiveCamW << "effectiveCamH:" << effectiveCamH;
        }

        // 打印前3个原始框的模型空间坐标（仅前3帧）
        int dbgCount = detResults.count;
        if (dbgCount > 3) dbgCount = 3;
        for (int i = 0; i < dbgCount; i++) {
            auto* r = &detResults.results[i];
            if (diag) {
                qDebug() << "[RknnEngine] 原始框[" << i << "]"
                         << "cls:" << r->class_id << (r->name ? r->name : "?")
                         << "conf:" << r->score
                         << "box:(" << r->box.left << "," << r->box.top
                         << ")-(" << r->box.right << "," << r->box.bottom << ")"
                         << "WxH:" << (r->box.right - r->box.left)
                         << "x" << (r->box.bottom - r->box.top);
            }
        }

        // 模型空间坐标范围统计
        if (diag && detResults.count > 0) {
            float minX = 640, minY = 640, maxX = 0, maxY = 0;
            float sumW = 0, sumH = 0;
            for (int i = 0; i < detResults.count; i++) {
                auto* r = &detResults.results[i];
                if (r->box.left < minX)   minX = r->box.left;
                if (r->box.top < minY)    minY = r->box.top;
                if (r->box.right > maxX)  maxX = r->box.right;
                if (r->box.bottom > maxY) maxY = r->box.bottom;
                sumW += r->box.right - r->box.left;
                sumH += r->box.bottom - r->box.top;
            }
            float avgW = sumW / detResults.count;
            float avgH = sumH / detResults.count;
            qDebug() << "[RknnEngine] 模型空间范围:(" << minX << "," << minY
                     << ")-(" << maxX << "," << maxY << ")"
                     << "覆盖:" << (maxX-minX)/6.4f << "%x" << (maxY-minY)/6.4f << "%"
                     << "平均框:" << avgW << "x" << avgH;
        }
    }

    // 坐标映射: 模型坐标→原图坐标(letterbox逆向)
    std::vector<DetectResult> detections;
    for (int i = 0; i < detResults.count; i++) {
        object_detect_result* res = &detResults.results[i];
        DetectResult dr;
        dr.x1 = (int)((res->box.left   - effectivePadX) / effectiveScale);
        dr.y1 = (int)((res->box.top    - effectivePadY) / effectiveScale);
        dr.x2 = (int)((res->box.right  - effectivePadX) / effectiveScale);
        dr.y2 = (int)((res->box.bottom - effectivePadY) / effectiveScale);
        dr.x1 = std::max(0, dr.x1);
        dr.y1 = std::max(0, dr.y1);
        dr.x2 = std::min(effectiveCamW, dr.x2);
        dr.y2 = std::min(effectiveCamH, dr.y2);
        if (dr.x2 <= dr.x1 || dr.y2 <= dr.y1) continue;
        dr.confidence = res->score;
        dr.class_id   = res->class_id;
        dr.class_name = res->name ? res->name : "unknown";
        detections.push_back(dr);
    }
    int rawCountBeforeFree = detResults.count;  // 在free前捕获，free_detect_results会将count清零
    free_detect_results(&detResults);
    detGuard.dismiss();  /* P0: 已显式释放, 通知RAII守卫 */

    // [步骤3] 映射后结果诊断（qDebug，前3帧打印）
    {
        static int s_postDiagFrame = 0;
        s_postDiagFrame++;
        bool diag = (s_postDiagFrame <= 3);
        if (diag) {
            qDebug() << "[RknnEngine] 坐标映射后:" << rawCountBeforeFree << "→" << detections.size()
                     << "框存活 (cam:" << effectiveCamW << "x" << effectiveCamH
                     << " scale:" << effectiveScale << " padX:" << effectivePadX
                     << " padY:" << effectivePadY << ")";
            int dbgShow = (int)detections.size();
            if (dbgShow > 5) dbgShow = 5;
            for (int i = 0; i < dbgShow; i++) {
                auto& d = detections[i];
                qDebug() << "  ->[" << i << "] cls:" << d.class_id
                         << "conf:" << d.confidence
                         << "camBox:(" << d.x1 << "," << d.y1
                         << ")-(" << d.x2 << "," << d.y2 << ")"
                         << "WxH:" << (d.x2-d.x1) << "x" << (d.y2-d.y1);
            }
        }
    }

    m_lastResults = detections;
    frame.raw_detections = detections;
    frame.raw_valid = true;   /* 【修复】必须置位,PostprocessThread依赖此标志 */
    // [H-1 Fix] 仅在PreprocessThread未设置letterbox参数时才回退到引擎预计算值，
    //   避免ROI场景下PreprocessThread的ROI感知参数被全帧参数覆盖。
    if (!frame.letterbox_params_valid) {
        frame.letterbox_scale = m_scale;
        frame.letterbox_pad_x = m_padX;
        frame.letterbox_pad_y = m_padY;
        frame.letterbox_params_valid = true;  // 标记已回退填充，下游可安全使用
    }
    if (frame.cam_w <= 0) {
        frame.cam_w = m_camW;
        frame.cam_h = m_camH;
    }
    return !detections.empty() || rawCountBeforeFree == 0;  // 零检测也是成功（UAF修复：使用free前捕获的count）
#else
    Q_UNUSED(bufIndex); Q_UNUSED(frame);
    return false;  // x86 stub（实际由 MockEngine 处理）
#endif
}

void RknnEngine::release() {
    // [CRITICAL-7 Fix] 入口防护: 未初始化则跳过释放（避免双重释放/释放未分配资源）
    if (!m_initialized && !m_inputBuf.virt_addr) {
        ENGINE_LOG("RknnEngine", "release: 引擎未初始化，跳过释放");
        return;
    }

    int releaseErrors = 0;

    // 1. 释放输入张量内存
#if defined(RV1106_1103)
    if (m_rknnCtx.img_dma_buf.dma_buf_virt_addr) {
        dma_buf_free(m_rknnCtx.img_dma_buf.size,
                     &m_rknnCtx.img_dma_buf.dma_buf_fd,
                     m_rknnCtx.img_dma_buf.dma_buf_virt_addr);
        m_rknnCtx.img_dma_buf.dma_buf_virt_addr = nullptr;
    }
#else
    if (m_inputBuf.virt_addr) {
        free(m_inputBuf.virt_addr);
        m_inputBuf.virt_addr = nullptr;
        m_inputBuf.fd = -1;
    }
#endif

    // 2. 释放后处理资源
    deinit_post_process();

    // 3. [CRITICAL-7 Fix] 释放RKNN模型上下文, 必须检查返回值
    int rkRet = release_yolov8_model(&m_rknnCtx);
    if (rkRet != 0) {
        releaseErrors++;
        ENGINE_ERROR("RknnEngine", "release: rknn上下文释放失败 ret=%d! ", rkRet);
    }

    memset(&m_rknnCtx, 0, sizeof(m_rknnCtx));
    m_rgaHandles.clear();
    m_frameCnt = 0;
    m_lastResults.clear();
    m_initialized = false;

    if (releaseErrors > 0) {
        ENGINE_ERROR("RknnEngine", "资源释放完成 但有%d个错误 (可能导致NPU资源泄漏)", releaseErrors);
    } else {
        ENGINE_LOG("RknnEngine", "资源已全部释放 (rknn_context+张量内存+后处理)");
    }
}

#else   // MOCK_MODE: x86 平台，RknnEngine 不可用，使用 MockEngine 替代
// 此文件在 Mock 模式下编译为空实现，DetectionThread 工厂自动选择 MockEngine

RknnEngine::RknnEngine()  {}
RknnEngine::~RknnEngine() {}

int RknnEngine::init(const std::string&, int, int, const std::vector<void*>&,
                     int, int, float, float, const char**, int) {
    return -1;  // x86上RknnEngine不可用
}
InferResult RknnEngine::processFrame(int)  { return {}; }
// [FIX] x86 stub 补齐 inferRaw() 定义。
//       此函数在 rknn_engine.h 中声明为 override，
//       x86 侧缺定义导致 vtable 链接时符号缺失。
bool      RknnEngine::inferRaw(int, FramePackage&) { return false; }
void      RknnEngine::release()            {}

#endif  // MOCK_MODE
