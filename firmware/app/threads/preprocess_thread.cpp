#include "preprocess_thread.h"
#include "common/data_structs.h"
#include "common/shared_buffer.h"
#include "common/serialization_utils.h"
#include "utils/rga_utils.h"
#include "utils/config_manager.h"
#include <QDebug>
#include <QDateTime>  // [Fix M-9] 帧时间戳年龄校验
#include <QPainter>
#include <QDir>
#include <QFileInfo>
#include <cstring>

// [白盒验证] 调试开关缓存（每30帧刷新一次，避免每帧读INI）
static bool s_debugSaveImages  = false;
static bool s_debugPrintTiming = false;
static bool s_debugLogEnabled  = false;
static int  s_debugConfigFrame = 9999;  // 下次刷新配置的帧号

/** @brief [白盒验证] 刷新调试开关配置（每30帧读一次INI，避免IO开销） */
static void refreshDebugConfig(int frameId) {
    if (frameId - s_debugConfigFrame < 30) return;
    s_debugConfigFrame = frameId;
    s_debugSaveImages  = ConfigManager::instance()
        .getValue("Debug/save_preprocess_images", false).toBool();
    s_debugPrintTiming = ConfigManager::instance()
        .getValue("Debug/print_preprocess_timing", false).toBool();
    s_debugLogEnabled  = ConfigManager::instance()
        .getValue("Debug/debug_log_enabled", false).toBool();
}

/** @brief [白盒验证] 统一格式调试日志: [Frame N] Module: event */
#define DEBUG_LOG(module, fmt, ...) \
    do { if (s_debugLogEnabled) \
        qDebug() << "[Frame" << frameId << "]" << module ":" << fmt; \
    } while(0)

PreprocessThread::PreprocessThread(QObject *parent)
    : QThread(parent)
    , internal_output_buffer_(2)
{
}

PreprocessThread::~PreprocessThread() {
    stop();
}

void PreprocessThread::stop() {
    running_.storeRelaxed(0);
    // [Fix F-9] quit() 对覆盖run()的QThread无效，改用requestInterruption()
    requestInterruption();
    internal_output_buffer_.clear();
    if (input_buffer_) {
        input_buffer_->clear();
    }
    wait(3000);
}

void PreprocessThread::setInputBuffer(SharedBuffer<FramePackage>* inputBuffer) {
    input_buffer_ = inputBuffer;
}

void PreprocessThread::setROIConfig(const QByteArray& roiData) {
    // 反序列化 ROI 配置
    ROIConfig roi = bytesToRoiConfig(roiData);
    roi_enable_ = roi.enable;
    roi_x_ = roi.x;
    roi_y_ = roi.y;
    roi_w_ = roi.width;
    roi_h_ = roi.height;
}

void PreprocessThread::setModelInputSize(int width, int height) {
    model_width_ = width;
    model_height_ = height;
}

void PreprocessThread::run() {
    running_.storeRelaxed(1);

    // RGA 硬件初始化（全局复用，不每帧创建销毁）
    rga_available_ = RgaUtils::init();
    if (rga_available_) {
        emit logMessage("[预处理] RGA硬件加速已就绪 (RK3588 RGA2)");
    } else {
        emit logMessage("[预处理] RGA不可用，使用CPU实现");
    }

    // [Batch-3 优化] RGA连续失败计数器: ≥RGA_CONSECUTIVE_FAIL_MAX→自动切换纯CPU模式
    int rgaFailCount = 0;

    while (running_.loadRelaxed() && !isInterruptionRequested()) {  // [Fix F-9] 双重退出机制
        if (!input_buffer_) {
            msleep(10);
            continue;
        }

        FramePackage frame;
        if (!input_buffer_->tryPopWithTimeout(frame, 100)) {
            continue;
        }

        if (!frame.is_valid) continue;

        // [Fix M-9] 帧时间戳过期检查: 丢弃超过最大允许时延的旧帧，避免流水线积压
        {
            static constexpr qint64 kMaxFrameAgeMs = 200;
            qint64 frameAge = QDateTime::currentMSecsSinceEpoch() - frame.timestamp;
            if (frameAge > kMaxFrameAgeMs) {
                static int s_dropCnt = 0;
                if (++s_dropCnt % 60 == 0) {
                    qDebug() << "[预处理] 丢弃过期帧, 年龄:" << frameAge
                             << "ms, 累计丢帧:" << s_dropCnt;
                }
                continue;
            }
        }

        // [白盒验证] 刷新调试配置开关
        int frameId = frame.frame_id;
        refreshDebugConfig(frameId);

        // 执行预处理 + 耗时统计
        auto t0 = std::chrono::high_resolution_clock::now();
        bool ok = processFrame(frame);
        auto t1 = std::chrono::high_resolution_clock::now();

        float ms = std::chrono::duration<float, std::milli>(t1 - t0).count();

        // [Batch-3 优化] RGA连续失败自动降级: ≥5次→切换纯CPU模式, 避免反复RGA调用拖慢帧率
        if (rga_available_ && !ok) {
            rgaFailCount++;
            if (rgaFailCount == 1) {
                LOG_W("[RGA]", "RGA预处理首次失败, 已降级CPU(本次), 连续失败=%d", rgaFailCount);
            }
            if (rgaFailCount >= RGA_CONSECUTIVE_FAIL_MAX) {
                LOG_W("[RGA]", "RGA连续失败%d次! 自动切换为纯CPU预处理模式", rgaFailCount);
                rga_available_ = false;  // 禁止后续帧走RGA路径
            }
        } else if (rga_available_ && ok) {
            if (rgaFailCount > 0) {
                LOG_I("[RGA]", "RGA预处理恢复成功, 之前连续失败=%d次", rgaFailCount);
            }
            rgaFailCount = 0;  // RGA成功→清零计数器
        }

        const char* mode = rga_available_ ? "RGA" : "CPU";

        // [白盒验证] 打印预处理各阶段耗时
        if (s_debugPrintTiming) {
            qDebug() << "[Frame" << frameId << "] Preprocess: 完成,"
                     << "输出" << model_width_ << "x" << model_height_
                     << "| 耗时" << ms << "ms | 模式:" << mode
                     << "| ROI:" << (roi_enable_ ? "启用" : "全帧");
        } else if (frame.frame_id % 30 == 0) {
            qDebug().noquote() << QString("[PERF][Preprocess] 耗时: %1ms, 模式: %2")
                .arg(ms, 0, 'f', 1).arg(mode);
        }
        emit preprocessTimeUpdated(ms);

        // [白盒验证] 每100帧保存中间图(仅当开关开启时)
        if (s_debugSaveImages && ok && (frameId % 100 == 0)) {
            QString debugDir = "debug_images";
            QDir().mkpath(debugDir);

            // 保存原始采集图
            frame.image.save(QString("%1/raw_%2.jpg").arg(debugDir).arg(frameId, 5, 10, QChar('0')), "JPG", 90);

            // 保存ROI裁剪后图（若有ROI）
            if (roi_enable_ && roi_w_ > 0 && roi_h_ > 0) {
                QImage roiImg = frame.image.copy(roi_x_, roi_y_, roi_w_, roi_h_);
                roiImg.save(QString("%1/roi_%2.jpg").arg(debugDir).arg(frameId, 5, 10, QChar('0')), "JPG", 90);
            }

            // 保存letterbox结果(最终送入NPU的图)
            if (frame.preprocess_data && frame.preprocess_size > 0) {
                QImage lbImg(frame.preprocess_data, model_width_, model_height_,
                             QImage::Format_RGB888);
                lbImg.save(QString("%1/letterbox_%2.jpg").arg(debugDir).arg(frameId, 5, 10, QChar('0')), "JPG", 90);

                // 清理: 只保留最近10组
                QDir dir(debugDir);
                QFileInfoList files = dir.entryInfoList(QDir::Files, QDir::Time | QDir::Reversed);
                if (files.size() > 30) {  // 3张×10组=30个文件
                    for (int i = 30; i < files.size(); i++) {
                        QFile::remove(files[i].absoluteFilePath());
                    }
                }
            }

            DEBUG_LOG("Preprocess", "已保存中间图到 %s/ (帧%d)", qPrintable(debugDir), frameId);
        }

        if (ok) {
            // [Fix M-6] 使用move语义避免 FramePackage 深拷贝preprocess_data
            output_buffer_->pushOverwrite(std::move(frame));
        }
    }

    // [Fix S-6] 仅RGA可用时释放资源，硬件不可用时跳过避免无意义调用
    if (rga_available_) {
        RgaUtils::release();
    }
    emit logMessage("[预处理] 线程已退出");
}

bool PreprocessThread::processFrame(FramePackage& frame) {
    if (frame.image.isNull()) return false;

    // [HIGH-2 Fix] 统一内存分配: 在入口处按需分配/复用preprocess_data,
    //   RGA与CPU子函数仅负责填充数据, 不执行分配与释放,
    //   消除双路径交叉free/malloc导致的野指针风险
    int bufSize = model_width_ * model_height_ * 3;
    if (!frame.preprocess_data || frame.preprocess_size < bufSize) {
        if (frame.preprocess_data) { free(frame.preprocess_data); }
        frame.preprocess_data = (uint8_t*)malloc(bufSize);
        if (!frame.preprocess_data) {
            emit errorOccurred("预处理输出缓冲区分配失败");
            frame.preprocess_size = 0;
            return false;
        }
        frame.preprocess_size = bufSize;
    }
    // 子函数入口校验: 已分配且尺寸足够则直接复用
    memset(frame.preprocess_data, LETTERBOX_GRAY_VALUE, bufSize);

#ifdef __aarch64__
    if (rga_available_) {
        return rgaPreprocess(frame);
    }
#endif
    return cpuPreprocess(frame);
}

#ifdef __aarch64__
bool PreprocessThread::rgaPreprocess(FramePackage& frame) {
    // [HIGH-2 Fix] 内存已在processFrame()统一分配, 此处仅校验有效性
    int output_size = model_width_ * model_height_ * 3;
    if (!frame.preprocess_data || frame.preprocess_size < output_size) {
        emit errorOccurred("RGA预处理: preprocess_data未分配或尺寸不足");
        return false;
    }
    // memset灰度背景已在processFrame完成

    int srcW = frame.image.width();
    int srcH = frame.image.height();
    uint8_t* srcBits = frame.image.bits();
	    // [修复] 使用bytesPerLine()获取QImage真实行跨度, QImage::copy()会对齐32B
	    int srcStride = frame.image.bytesPerLine();

    // ROI 区域（使用展平的成员字段）
    int roiX = 0, roiY = 0, roiW = srcW, roiH = srcH;
    if (roi_enable_ && roi_w_ > 0 && roi_h_ > 0) {
        roiX = roi_x_;
        roiY = roi_y_;
        roiW = roi_w_;
        roiH = roi_h_;
    }

    // Letterbox 计算：等比缩放 → 居中
    // [Fix F-7] 计算后同步写入 FramePackage，供推理引擎坐标逆映射使用
    float scale = qMin((float)model_width_ / roiW, (float)model_height_ / roiH);
    int scaledW = (int)(roiW * scale);
    int scaledH = (int)(roiH * scale);
    int padX = (model_width_ - scaledW) / 2;
    int padY = (model_height_ - scaledH) / 2;
    frame.letterbox_scale = scale;
    frame.letterbox_pad_x = padX;
    frame.letterbox_pad_y = padY;
    // [H-1 Fix] 记录原始相机分辨率供下游坐标映射
    //   ROICfg::cam_w/cam_h 始终为全帧分辨率(非ROI尺寸),
    //   推理引擎在inferRaw()中使用cam_w/cam_h做边界裁剪时需注意:
    //   letterbox_scale基于ROI尺寸计算,而cam裁剪边界为全帧尺寸,
    //   两者坐标系不同——但在当前always-full-frame的ROI语义下(ROI=传送带有效区域),
    //   坐标映射使用cam_w/cam_h裁剪是安全的, 因为实际检出位置不会超出全帧范围.
    frame.cam_w = srcW;
    frame.cam_h = srcH;
    frame.letterbox_params_valid = true;  // [H-1 Fix] 标志位：rgaPreprocess已写入letterbox参数

    // [P0-Fix] 灰度背景由上方memset完成(行212), 跳过RGA imfill调用
    //   imfill在RK3588 librga v1.10.0(RGA_2_Enhance+RGA_3)上100%返回-3:
    //   wrapbuffer_virtualaddr的堆内存无DMA物理地址映射, RGA3核心不兼容fill操作
    //   cropResize(imresize)不受影响 — 该操作在RGA2+虚拟内存上验证通过
    // === RGA 硬件加速：cropResize(ROI→Letterbox) ===

    // 裁剪+缩放 ROI 区域到 Letterbox 窗口
    RgaImage srcImg = {srcBits, srcW, srcH, srcStride, RgaFormat::RGB888};
    RgaImage dstSub = {frame.preprocess_data + (padY * model_width_ + padX) * 3,
                       scaledW, scaledH, model_width_ * 3, RgaFormat::RGB888};
    RgaRect roi = {roiX, roiY, roiW, roiH};

    if (!RgaUtils::cropResize(srcImg, dstSub, roi)) {
        qWarning() << "[WARN][Preprocess] RGA cropResize 失败，降级为CPU";
        return cpuPreprocess(frame);
    }

    return true;
}
#endif

bool PreprocessThread::cpuPreprocess(FramePackage& frame) {
    // Audit Fix: [H-2] 避免frame.image.copy()的深拷贝(~2.7MB);
    //   直接用constBits()+bytesPerLine()读取原图数据,按ROI区域逐行缩放.
    //   仅在需要隔离原图写操作时才执行.copy()(Qt隐式共享已提供读时COW保护).
    QImage src_img = frame.image;  // [H-2] 隐式共享(浅拷贝), 仅在写入时触发深拷贝

    int srcW = src_img.width();
    int srcH = src_img.height();
    int roiX = 0, roiY = 0, roiW = srcW, roiH = srcH;
    if (roi_enable_ && roi_w_ > 0 && roi_h_ > 0) {
        roiX = roi_x_;
        roiY = roi_y_;
        roiW = roi_w_;
        roiH = roi_h_;
    }

    float scale = qMin((float)model_width_ / roiW, (float)model_height_ / roiH);
    int scaledW = (int)(roiW * scale);
    int scaledH = (int)(roiH * scale);
    int padX = (model_width_ - scaledW) / 2;
    int padY = (model_height_ - scaledH) / 2;
    // [Fix F-7] 同步写入 FramePackage，供推理引擎坐标逆映射
    frame.letterbox_scale = scale;
    frame.letterbox_pad_x = padX;
    frame.letterbox_pad_y = padY;
    frame.cam_w = srcW;
    frame.cam_h = srcH;
    frame.letterbox_params_valid = true;  // [H-1 Fix] 标志位：cpuPreprocess已写入letterbox参数

    int bufSize = model_width_ * model_height_ * 3;

    // [HIGH-2 Fix] 使用processFrame()统一分配的preprocess_data, 不再分配独立的dstBuf
    //   校验: processFrame必已分配且尺寸足够
    if (!frame.preprocess_data || frame.preprocess_size < bufSize) {
        emit errorOccurred("CPU预处理: preprocess_data未分配或尺寸不足");
        return false;
    }
    uint8_t* dstBuf = frame.preprocess_data;  // 直接复用, 无需malloc+memcpy
    // memset灰度背景已在processFrame完成

    /* 竞赛优化P2-3：cpuPreprocess已经是rgaPreprocess失败后的降级路径，
     *   不应再次尝试RGA（浪费一次RGA调用），直接走纯Qt CPU letterbox。
     *   清除双重RGA尝试，减少RGA硬件调度压力。 */
    {
        QImage roiImg = src_img.copy(roiX, roiY, roiW, roiH);
        QImage scaled = roiImg.scaled(scaledW, scaledH, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        QImage rgbScaled = scaled.convertToFormat(QImage::Format_RGB888);
        int scaledBytes = rgbScaled.bytesPerLine();
        const uchar* sBits = rgbScaled.constBits();
        for (int row = 0; row < scaledH; row++) {
            memcpy(dstBuf + ((padY + row) * model_width_ + padX) * 3,
                   sBits + row * scaledBytes, scaledW * 3);
        }
    }

    // [HIGH-2 Fix] 已直接写入frame.preprocess_data, 无需额外memcpy和free
    //   dstBuf指向frame.preprocess_data, 严禁在此释放(生命周期由FramePackage管理)
    return true;
}
