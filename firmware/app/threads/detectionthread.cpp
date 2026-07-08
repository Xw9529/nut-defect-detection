#include "detectionthread.h"
#include "common/data_structs.h"
#include "common/shared_buffer.h"
#include "utils/config_manager.h"
#include "common/debug_utils.h"  // [白盒验证] 统一格式调试日志
// [Mock模式兼容] Mock模式用 MockEngine，非Mock模式用 RknnEngine
#ifdef MOCK_MODE
#include "engine/mock_engine.h"
#else
#include "engine/rknn_engine.h"
#endif
#include <QDebug>
// [Fix H-8] QDateTime include removed — frame age check moved to PreprocessThread only
#include <pthread.h>    // CPU亲和绑定

// ========== 工厂（平台自适应） ==========
// [Mock模式兼容] Mock模式 → MockEngine；非Mock(ARM)模式 → RknnEngine
BaseInferEngine* DetectionThread::createEngine(const QString& modelPath) {
    Q_UNUSED(modelPath)
#ifdef MOCK_MODE  // [Mock模式兼容]
    qDebug() << "[推理] Mock模式: 自动选择MockEngine (模拟推理模式)";
    return new MockEngine();
#else
    return new RknnEngine();
#endif
}

// ========== 构造/析构 ==========
DetectionThread::DetectionThread(const QString& modelPath, QObject *parent)
    : QThread(parent)
    , modelPath_(modelPath)
    , internalBuf_(2)
{
}

// 严格拓扑销毁顺序 — 先停推理线程(等待所有在途任务完成)，
// 再释放RKNN实例(避免NPU DMA非法写入→内核panic)
DetectionThread::~DetectionThread() {
    stop();                     // 1. 等待 run() 内 engine_->release() 完成
    /* 修复P0-7：stop()执行wait(3000)后检查线程是否真正退出。
     *   若线程仍在run()中(可能在engine_->processFrame()内阻塞)，
     *   此时delete engine_会导致use-after-free崩溃。
     *   改为：仅在线程确认退出后才释放engine_，否则保留对象(可控泄漏优于崩溃)。 */
    if (isRunning()) {
        qCritical() << "[推理] P0-7修复：线程stop()后仍未退出，"
                     << "保留engine_防止use-after-free崩溃(内存泄漏可控)";
    } else {
        delete engine_;         // 2. 线程已安全退出→释放引擎
        engine_ = nullptr;      // 3. 标记空指针
    }
}

// ========== 启停 ==========
void DetectionThread::stop() {
    running_.storeRelaxed(0);
    // [Fix F-9] quit() 对覆盖run()的QThread无效，改用requestInterruption()
    requestInterruption();

    // [Fix C-3] 从stop()中移除engine_->release()调用:
    //   1. stop()由调用者线程(UI/析构)执行，而engine_->release()必须在推理线程上下文中调用
    //   2. run()退出时已调用engine_->release()(第243行)，此处再次调用会导致双重释放
    //   3. stop()只负责发信号/清缓冲/等待线程退出，资源释放由run()和~DetectionThread()负责

    internalBuf_.clear();
    if (inputBuffer_) {
        inputBuffer_->clear();
    }
    wait(3000);
}

// ========== 管道接口 ==========
void DetectionThread::setInputBuffer(SharedBuffer<FramePackage>* buf) {
    inputBuffer_ = buf;
}
void DetectionThread::setOutputBuffer(SharedBuffer<FramePackage>* buf) {
    if (buf) {
        extOutBuffer_ = buf;
        outputBuffer_ = buf;
    }
}
void DetectionThread::setNpuCoreNum(int n) { npuCoreNum_ = n; }
void DetectionThread::setSkipFrame(int n)  { skipFrame_ = qMax(1, n); }

// ========== 主循环 ==========
void DetectionThread::run() {
    running_.storeRelaxed(1);

    /* 竞赛优化：推理线程设为高优先级，确保NPU推理不被UI/IO阻塞。
     *   HighPriority仅次于TimeCritical(摄像头)，优先于Normal(UI/default)。 */
    setPriority(QThread::HighPriority);

    // CPU 大核亲和绑定（RK3588: 推理绑定 A76 大核 4/5/6/7，减少调度颠簸）
#ifndef MOCK_MODE  // [Mock模式兼容] x86 无需 ARM CPU 绑核
    {
        cpu_set_t cpuset;
        CPU_ZERO(&cpuset);
        CPU_SET(4, &cpuset);   // A76 大核 4/5（推理线程，模型加载+NPU推理为主）
        CPU_SET(5, &cpuset);
        int ret = pthread_setaffinity_np(pthread_self(), sizeof(cpuset), &cpuset);
        if (ret != 0) {
            emit logMessage(QString("[推理] CPU亲和绑定失败, errno=%1").arg(ret));
        }
        // 注: CameraThread 和 UI 线程默认由内核调度到 A55 小核 0-3
    }
#endif

    emit logMessage("[推理] 线程启动，正在加载模型...");

    // 平台工厂创建引擎
    engine_ = createEngine(modelPath_);
    if (!engine_) {
        emit errorOccurred("推理引擎创建失败");
        running_.storeRelaxed(0);
        return;
    }

    // 读取配置
    int   camW   = ConfigManager::instance().getValue("Camera/Width", 1280).toInt();
    int   camH   = ConfigManager::instance().getValue("Camera/Height", 720).toInt();
    float conf   = ConfigManager::instance().getValue("Model/ConfThreshold", 0.35f).toFloat();
    float nms    = ConfigManager::instance().getValue("Model/NmsThreshold", 0.45f).toFloat();
    // [Fix M-7] 从ConfigManager读取跳帧数，覆盖外部setSkipFrame()的默认值，
    //   确保实际行为与配置文件一致(production SkipFrame=3)
    skipFrame_ = ConfigManager::instance().getValue("Model/SkipFrame", 3).toInt();
    skipFrame_ = qMax(1, skipFrame_);
    // [分级阈值] 读取分类别置信度阈值，未配置时回退到全局conf值
    float confScratch = ConfigManager::instance().getValue("Model/ConfThresholdScratch", conf).toFloat();
    float confChip    = ConfigManager::instance().getValue("Model/ConfThresholdChip", conf).toFloat();
    float confStain   = ConfigManager::instance().getValue("Model/ConfThresholdStain", conf).toFloat();

    // [Fix] 诊断日志：确认运行时实际生效的阈值，辅助排查INI解析/配置问题
    emit logMessage(QString("[推理] 阈值配置 — 置信度: %1, NMS: %2, 跳帧: %3")
        .arg(conf, 0, 'f', 2).arg(nms, 0, 'f', 2).arg(skipFrame_));
    emit logMessage(QString("[推理] 分级阈值 — scratch:%1 chip:%2 stain:%3")
        .arg(confScratch, 0, 'f', 2).arg(confChip, 0, 'f', 2).arg(confStain, 0, 'f', 2));

    // 初始化引擎（x86 MockEngine 自动忽略无用参数）
    // [Fix B5] rgaHandles传{}因异步模式走inferRaw路径(用preprocess_data,不依赖RGA句柄)
    //   同步模式(processFrame)需要RGA句柄, 当前config默认AsyncPostProcess=true故安全
    //   若需同步模式, 需从PreprocessThread获取RGA context填充此参数
    int ret = engine_->init(modelPath_.toStdString(),
                            camW, camH, {},
                            npuCoreNum_, skipFrame_,
                            conf, nms, nullptr, 3);
    if (ret != 0) {
        emit errorOccurred("模型加载失败，请检查模型文件路径和RKNN驱动");
        emit modelStatusChanged(false, "模型加载失败");
        running_.storeRelaxed(0);
        return;
    }

    // [分级阈值] 在init_post_process之后设置分类别置信度阈值
#ifndef MOCK_MODE  // [Mock模式兼容] MockEngine::init() 未调用 init_post_process，跳过阈值设置
    init_per_class_thresholds(confScratch, confChip, confStain);
    // [BugFix-3] 读取跨类NMS配置并应用
    bool crossClassNms = ConfigManager::instance()
        .getValue("Model/CrossClassNms", true).toBool();
    set_cross_class_nms(crossClassNms);
#endif

    emit modelStatusChanged(true, "模型加载成功");
    emit logMessage(QString("[推理] 模型加载完成，输入尺寸: %1x%2，NPU核心: %3，跳帧: %4")
                    .arg(engine_->getModelWidth())
                    .arg(engine_->getModelHeight())
                    .arg(npuCoreNum_)
                    .arg(skipFrame_));

    // 异步后处理开关（启动时一次性读取，运行中不切换）
    bool asyncPost = ConfigManager::instance()
        .getValue("Pipeline/AsyncPostProcess", true).toBool();
    emit logMessage(QString("[推理] 异步后处理: %1").arg(asyncPost ? "ON(流水线拆分)" : "OFF(串行)"));

    // 推理主循环
    while (running_.loadRelaxed() && !isInterruptionRequested()) {  // [Fix F-9] 双重退出机制
        if (!inputBuffer_) {
            msleep(10);
            continue;
        }

        FramePackage frame;
        if (!inputBuffer_->tryPopWithTimeout(frame, 100)) {
            continue;
        }
        if (!frame.is_valid || frame.image.isNull()) continue;

        // [Fix H-8] 移除重复的帧年龄检查。
        //   PreprocessThread已执行相同的200ms过期检查(尽早丢弃节省下游算力)，
        //   此处再次检查浪费了已完成的预处理工作(ROI/缩放/Letterbox)。
        //   仅保留轻量级诊断日志用于端到端延迟监控。

        auto t0 = std::chrono::high_resolution_clock::now();

        if (asyncPost) {
            // 异步模式：仅NPU推理，raw_detections存入帧包，转换由Postprocess线程完成
            bool ok = engine_->inferRaw(frame.buf_index, frame);
            auto t1 = std::chrono::high_resolution_clock::now();
            float ms = std::chrono::duration<float, std::milli>(t1 - t0).count();
            if (!ok) {
                // [Fix D1] inferRaw失败(跳帧/全过滤)时仍转发帧到输出缓冲，
                //   确保VideoWidget持续刷新画面。raw_valid保持false→Postprocess仅透传图像。
                static int s_inferFailCnt = 0;
                if (++s_inferFailCnt % 60 == 0) {
                    qDebug() << "[推理线程] inferRaw跳过, 帧ID:" << frame.frame_id
                             << "累计:" << s_inferFailCnt;
                }
                frame.raw_valid = false;  // Audit Fix: [H-3] 推理失败/跳帧时raw_valid=false,
                // PostprocessThread仅透传图像不做检测(空场景卫士依赖raw_valid=true).
                // 若此处不置false,降级帧将被当作正常检测帧送入后处理管线.
                // fall through to pushOverwrite below
            } else {
                emit inferTimeUpdated(0, ms, 0);
                frame.raw_valid = true;
            }
        } else {
            // [Fix C-4] 同步模式（串行兜底）：推理结果填充raw_detections，
            //   不再自行构建DetectionBox+跳过Postprocess过滤管线。
            //   PostprocessThread统一执行: 空场景卫士→4层几何过滤→ROI→缺陷等级分类→跟踪,
            //   确保同步/异步路径过滤规则完全一致。
            InferResult result = engine_->processFrame(frame.buf_index);
            emit inferTimeUpdated(result.preprocess_ms, result.infer_ms, result.postprocess_ms);
            frame.raw_detections = result.detections;  // 坐标已映射到相机空间(processFrame完成)
            frame.raw_valid = true;   // [Fix C-4] 置true使PostprocessThread走完整过滤链路
            // [Fix C-4] 设置相机分辨率供PostprocessThread的面积占比过滤使用
            frame.cam_w = camW;
            frame.cam_h = camH;
            // [Fix C-4] processFrame内部已完成坐标映射, letterbox参数无需再传
            frame.letterbox_params_valid = false;
            frame.results.clear();  // PostprocessThread将重新填充
        }

        frameCount_++;
        // [Fix M-6] 使用move语义避免 FramePackage 深拷贝preprocess_data
        outputBuffer_->pushOverwrite(std::move(frame));

        // [白盒验证] 统一格式调试日志
        DBG_LOG0(frame.frame_id, "Infer",
            QString("完成, 原始框%1个").arg(frame.raw_detections.size()));
    }

    // 释放引擎资源
    if (engine_) {
        engine_->release();
    }
    emit logMessage("[推理] 线程退出，模型资源已释放");
}
