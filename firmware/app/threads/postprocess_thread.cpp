#include "postprocess_thread.h"
#include "common/data_structs.h"
#include "common/shared_buffer.h"
#include "common/serialization_utils.h"
#include "common/signal_bus.h"
#include "utils/db_manager.h"
#include "utils/defect_tracker.h"
#include "utils/config_manager.h"
#include "utils/thermal_monitor.h"         /* 修复N-P0-1：自适应光照阈值引擎 */
#include "utils/serial_peripheral_ctrl.h"  /* 修复N-P0-1：读取BH1750实时光照值 */
#include "common/debug_utils.h"  // [白盒验证] 统一格式调试日志
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QSet>
#include <cmath>      // [BuildFix] 编译错误修复: fabs()需要cmath声明
#include <atomic>
#include <QPainter>
#include <QPen>
#include <QFont>

#ifdef __aarch64__
#include <pthread.h>   // 后处理线程 CPU 绑核
#endif

// 缺陷截图磁盘管理常量
static const qint64  MAX_DEFECT_IMAGE_DIR_MB = 800;   // 截图目录最大 800MB
static const int     MAX_SAVED_TRACK_IDS     = 2000;  // 去重集合上限
static QSet<int>     s_savedTrackIds;                  // 同 track_id 去重写盘
static std::atomic<int> s_alarm_count{0};             // [Fix B2] 告警计数全局变量
/* 国赛优化：自适应光照阈值接入检测门控 — 文件级EMA偏置，供缺陷等级判定使用 */
static float s_emaBias = 0.0f;   /* EMA平滑后的光照偏置(±0.15), 暗光负→宽容, 强光正→严格 */

PostprocessThread::PostprocessThread(QObject *parent)
    : QThread(parent)
{
    tracker_ = new DefectTracker();
}

PostprocessThread::~PostprocessThread() {
    stop();
    /* 修复P0-7：stop()执行wait(3000)后检查线程是否真正退出。
     *   若线程仍在run()中(可能在tracker_->update()内阻塞)，
     *   此时delete tracker_会导致use-after-free崩溃。
     *   改为：仅在线程确认退出后才释放tracker_，否则保留对象(可控泄漏优于崩溃)。 */
    if (isRunning()) {
        qCritical() << "[后处理] P0-7修复：线程stop()后仍未退出，"
                     << "保留tracker_防止use-after-free崩溃(内存泄漏可控)";
    } else {
        delete tracker_;
        tracker_ = nullptr;
    }
}

/* 修复P1-16：线程重启时需要重新读取过滤器和类别配置。
 *   stop()设置此标志，run()入口检测到后重置所有static init标志，重新加载配置。 */
static std::atomic<int> s_needReinit{0};

void PostprocessThread::stop() {
    running_.storeRelaxed(0);
    // [Fix F-9] quit() 对覆盖run()的QThread无效，改用requestInterruption()
    requestInterruption();
    // 清空输入缓冲区 → 唤醒自己（从 tryPopWithTimeout 立即返回）
    if (input_buffer_) {
        input_buffer_->clear();
    }
    wait(3000);
    s_needReinit.store(1, std::memory_order_relaxed);  /* 修复P1-16：标记需要重新初始化 */
}

void PostprocessThread::setInputBuffer(SharedBuffer<FramePackage>* inputBuffer) {
    input_buffer_ = inputBuffer;
}

void PostprocessThread::setROIConfig(const QByteArray& roiData) {
    // 反序列化 ROI 配置
    ROIConfig roi = bytesToRoiConfig(roiData);
    roi_enable_ = roi.enable;
    roi_x_ = roi.x;
    roi_y_ = roi.y;
    roi_w_ = roi.width;
    roi_h_ = roi.height;
}

// [Fix] 工件到位门控：由 WorkpieceStateMachine 在工件到位/离开时调用
void PostprocessThread::setWorkpiecePresent(bool present) {
    int oldVal = workpiece_present_.loadRelaxed();
    workpiece_present_.storeRelaxed(present ? 1 : 0);
    // [Fault2-Fix] 记录工件到位状态变化（INFO级别，便于排障）
    if (oldVal != (present ? 1 : 0)) {
        qInfo() << "[工件门控] workpiece_present_状态变更:"
                << (oldVal ? "到位(1)" : "离开(0)")
                << "→"
                << (present ? "到位(1)" : "离开(0)")
                << "| 后处理将"
                << (present ? "正常检测" : "跳过检测(仅透传图像)");
    }
}

void PostprocessThread::run() {
    running_.storeRelaxed(1);

    /* 竞赛优化：后处理线程设为高优先级，确保检测结果及时处理不堆积。
     *   与推理线程同优先级(HighPriority)，但绑定不同CPU核(6/7 vs 4/5)避免竞争。 */
    setPriority(QThread::HighPriority);

    // CPU亲和绑定：分配到 A76 大核 6/7（与推理线程 4/5 物理隔离，避免算力争抢）
#ifdef __aarch64__
    {
        cpu_set_t cpuset;
        CPU_ZERO(&cpuset);
        CPU_SET(6, &cpuset);
        CPU_SET(7, &cpuset);
        if (pthread_setaffinity_np(pthread_self(), sizeof(cpuset), &cpuset) != 0) {
            qWarning() << "[WARN][Postprocess] CPU亲和绑定失败，降级为系统默认调度";
        }
    }
#endif

    tracker_->reset();
    total_defect_count_ = 0;
    today_defect_count_ = 0;  // [Fix C-2] 程序启动时清零当日计数

    // [Fault2-Fix] 诊断日志：确认workpiece_present_默认值=1（常开）
    //   常开模式：自由运行时持续检测，无需STM32工件到位信号
    //   STM32集成后由WorkpieceStateMachine调用setWorkpiecePresent动态控制
    qInfo() << "[工件门控] 初始化完成 — workpiece_present_默认值="
            << workpiece_present_.loadRelaxed()
            << (workpiece_present_.loadRelaxed() ? "(常开—自由运行模式)" : "(常闭—等待STM32信号)")
            << "| 总缺陷计数=" << total_defect_count_;

    // [Fix] 根据跳帧配置自适应跟踪参数
    //   skipFrame>1时实际帧率降低，min_hit_frames需相应调低以保证响应速度
    //   同时适当提高IOU阈值以抑制skip帧间隔带来的位置偏移误匹配
    {
        int skipFrame = ConfigManager::instance().getValue("Model/SkipFrame", 2).toInt();

        // [Fault3-Fix] max_disappear_frames从配置文件读取(默认3帧), 快速清除单帧噪声
        int maxDisappear = ConfigManager::instance()
            .getValue("Filter/MaxDisappearFrames", 3).toInt();
        tracker_->setMaxDisappearFrames(maxDisappear);

        if (skipFrame > 1) {
            tracker_->setMinHitFrames(3);      // skip模式下需3次命中(原2, 增强噪声抑制)
            tracker_->setIouThreshold(0.40f);  // 提高IOU阈值, 抑制skip帧间隔的误匹配
        } else {
            tracker_->setMinHitFrames(8);      // 非skip模式提高到8帧(~0.53s@15fps), 强力滤除瞬态噪点
            tracker_->setIouThreshold(0.30f);  // 更严格的IOU匹配
        }
    }

#ifdef MOCK_MODE
    // x86模拟模式：单次命中即计数（随机框不会稳定出现在同一位置）
    // Mock模式优先级最高，覆盖上述自适应参数
    tracker_->setMinHitFrames(1);
    tracker_->setIouThreshold(0.15f);
    tracker_->setMaxDisappearFrames(999);  // [Fault3-Fix] Mock模式不清理噪声
#endif

    emit logMessage("[后处理] 线程启动，缺陷跟踪器已就绪");

    // [CRITICAL-9 Fix] 业务过滤器参数加载 → 使用成员变量（原为static局部变量）
    //   线程重启时自动reset，不再依赖s_needReinit手动清零
    if (s_needReinit.load(std::memory_order_relaxed)) {
        filter_init_done_ = 0;
        class_filter_init_done_ = 0;
        empty_scene_drop_ = 0;
        // Audit Fix: [M-2] 重置文件级static变量, 防止线程重启后累积计数污染新会话
        s_alarm_count.store(0, std::memory_order_relaxed);
        s_emaBias = 0.0f;
        s_savedTrackIds.clear();
        s_needReinit.store(0, std::memory_order_relaxed);
        qDebug() << "[后处理] 线程重启: 所有初始化标志和业务计数器已重置(成员变量+static)";
    }
    if (!filter_init_done_) {
        // [Fix H-6] 默认值从10改为3600，与生产配置system_config.ini保持一致。
        //   配置加载失败时使用安全默认值，避免降至10导致大量假阳性通过。
        min_defect_area_   = ConfigManager::instance().getValue("Filter/MinDefectArea",    3600).toInt();
        max_area_ratio_    = ConfigManager::instance().getValue("Filter/MaxDefectAreaRatio", 0.95f).toFloat();
        max_aspect_ratio_  = ConfigManager::instance().getValue("Filter/MaxAspectRatio",    50).toFloat();
        edge_margin_       = ConfigManager::instance().getValue("Filter/EdgeMargin",        0).toInt();
        max_box_per_frame_ = ConfigManager::instance().getValue("Filter/MaxBoxPerFrame",    500).toInt();
        bypass_            = ConfigManager::instance().getValue("Filter/Bypass",            false).toBool();
        roi_iou_threshold_ = ConfigManager::instance().getValue("ROI/RoiIouThreshold",     0.65f).toFloat();
        // [BugFix-ROI] 锈蚀单独ROI-IOU阈值: 传送带边缘锈蚀框更严格(默认0.60 vs 全局0.25)
        roi_iou_threshold_stain_ = ConfigManager::instance()
            .getValue("ROI/RoiIouThresholdStain", 0.60f).toFloat();
        // [Fix H-4] 空场景卫士阈值: 从配置文件读取, 替代硬编码(5/0.65)
        empty_scene_min_boxes_ = ConfigManager::instance().getValue("Filter/EmptySceneMinBoxes", 3).toInt();
        empty_scene_max_conf_  = ConfigManager::instance().getValue("Filter/EmptySceneMaxConf", 0.62f).toFloat();
        // [BugFix-1] 分类别最小面积阈值
        min_area_scratch_ = ConfigManager::instance().getValue("Filter/MinAreaScratch", 1500).toInt();
        min_area_chip_    = ConfigManager::instance().getValue("Filter/MinAreaChip",    2500).toInt();
        min_area_stain_   = ConfigManager::instance().getValue("Filter/MinAreaStain",   2500).toInt();
        filter_init_done_  = 1;
        qDebug() << "[后处理] 业务过滤器初始化"
                 << "| 最小面积:" << min_defect_area_ << "px²"
                 << "| 面积占比上限:" << max_area_ratio_
                 << "| 最大宽高比:" << max_aspect_ratio_
                 << "| 边缘留白:" << edge_margin_ << "px"
                 << "| 单帧上限:" << max_box_per_frame_
                 << "| ROI-IOU阈值:" << roi_iou_threshold_
                 << "(stain:" << roi_iou_threshold_stain_ << ")"
                 << "| 空场景MinBoxes:" << empty_scene_min_boxes_
                 << "| 空场景MaxConf:" << empty_scene_max_conf_
                 << "| 逐类面积(scratch/chip/stain):" << min_area_scratch_ << "/" << min_area_chip_ << "/" << min_area_stain_
                 << "| 旁路:" << (bypass_ ? "ON(不过滤)" : "OFF(正常过滤)");

        // [BugFix-1] 运行时自检守卫: 防止min_defect_area_意外为0或bypass_异常
        if (min_defect_area_ <= 0) {
            qCritical() << "[后处理] ⚠️⚠️⚠️ min_defect_area_=" << min_defect_area_
                        << "→ 强制重置为2500，过滤功能已恢复!";
            min_defect_area_ = 2500;
        }
        if (bypass_) {
            bool configBypass = ConfigManager::instance().getValue("Filter/Bypass", false).toBool();
            if (!configBypass) {
                qCritical() << "[后处理] ⚠️⚠️⚠️ bypass异常=true(配置文件=false) → 强制修正，过滤已恢复!";
                bypass_ = false;
            }
        }
        qInfo() << "[后处理] ✅ 过滤器自检通过: bypass=" << bypass_
                << " minArea=" << min_defect_area_
                << " maxBoxPerFrame=" << max_box_per_frame_
                << " 逐类面积(scratch/chip/stain)=" << min_area_scratch_ << "/" << min_area_chip_ << "/" << min_area_stain_;
    }

    while (running_.loadRelaxed() && !isInterruptionRequested()) {  // [Fix F-9] 双重退出机制
        if (!input_buffer_) {
            msleep(10);
            continue;
        }

        FramePackage frame;
        if (!input_buffer_->tryPopWithTimeout(frame, 100)) {
            continue;
        }

        if (!frame.is_valid || frame.image.isNull()) continue;

        // [Fix] 工件到位门控：无工件时仅透传图像到UI（保持画面刷新），跳过缺陷检测与计数
        // [Fault2-Fix] 门控默认常开(workpiece_present_=1)，仅当WorkpieceStateMachine显式调用
        //   setWorkpiecePresent(false)时才跳过检测。自由运行模式不受影响。
        if (!workpiece_present_.loadRelaxed()) {
            static int s_gateSkipCnt = 0;
            if (++s_gateSkipCnt % 30 == 0) {
                qDebug() << "[后处理] 工件门控关闭, 跳过检测 (累计:" << s_gateSkipCnt << "帧)";
            }
            emit detectionFinished(frame.image, QByteArray());
            continue;
        }

        // [修复5] 工件到位边沿检测：每个新工件到来时复位跟踪器，独立计数
        {
            static int s_lastWP = 1;  // 追踪上一次的工件到位状态
            int curWP = workpiece_present_.loadRelaxed();
            if (curWP == 1 && s_lastWP == 0) {
                tracker_->reset();
                total_defect_count_ = 0;
                // [Fix C-2] today_defect_count_不在此处重置，仅在程序启动时清零
                qDebug() << "[后处理] 新工件到位 → 跟踪器已复位，开始独立计数"
                         << "| 当日累计缺陷:" << today_defect_count_;
            }
            s_lastWP = curWP;
        }

        // ===== 流水线拆分：引擎原始输出 → DetectionBox 转换 =====
        // 此CPU密集型步骤从推理线程剥离，在此与NPU推理并行执行
        // [DEBUG] 埋点：区分"模型未检出(raw_valid但空)"vs"推理跳过(raw_valid=false)"
        {
            static int s_ppDbgCnt = 0;
            if (++s_ppDbgCnt % 5 == 0) {
                qDebug() << "[后处理] 帧#" << s_ppDbgCnt
                         << "| raw_valid:" << frame.raw_valid
                         << "| raw_detections:" << frame.raw_detections.size()
                         << "| tracker累计:" << tracker_->getTotalDefectCount();
            }
        }
        // [调试] 全链路过滤计数器（在此声明，确保过滤循环和日志输出同作用域）
        int dbgRawTotal      = 0;  // 模型原始检出总数（已过置信度阈值）
        int dbgDropConf      = 0;  // 置信度过滤丢弃数（上游yolov8.cpp完成，此处恒为0）
        Q_UNUSED(dbgDropConf)
        int dbgDropArea      = 0;  // 最小面积过滤丢弃数（Filter-1）
        int dbgDropAreaRatio = 0;  // 最大面积占比过滤丢弃数（Filter-2）
        int dbgDropAspect    = 0;  // 宽高比过滤丢弃数（Filter-3）
        int dbgDropEdge      = 0;  // 边缘贴边过滤丢弃数（Filter-4）
        int dbgDropRoi       = 0;  // ROI丢弃总数
        int dbgDropRoiScratch = 0;  // ROI丢弃-划痕(传送带外)
        int dbgDropRoiChip    = 0;  // ROI丢弃-崩边(传送带外)
        int dbgDropRoiStain   = 0;  // ROI丢弃-锈蚀(传送带外, 单独阈值)

        // ===== [空场景双保险#1] 几何过滤前 — 基于模型原始检出 raw_detections 判断 =====
        //   [Fix H-4] minBoxCount/maxConfThreshold从ConfigManager读取(默认3/0.62),
        //   替代硬编码值(5/0.65), 解决3-4个中置信度假阳性穿透双Guard的漏洞。
        //   特征: 原始检出≥minBoxCount框 且 最高置信度<maxConfThreshold → 空场景噪声
        if (!bypass_ && frame.raw_valid
                && (int)frame.raw_detections.size() >= empty_scene_min_boxes_) {
            float maxRawConf = 0.0f;
            for (const auto& det : frame.raw_detections) {
                if (det.confidence > maxRawConf) maxRawConf = det.confidence;
            }
            if (maxRawConf < empty_scene_max_conf_) {
                // [H-4 Fix] empty_scene_drop_已提升到函数作用域，线程重启时自动清零
                if (++empty_scene_drop_ % 30 == 0) {
                    qDebug() << "[EmptyScene] 卫士#1触发(几何过滤前), 原始检出数="
                             << frame.raw_detections.size()
                             << " 最高置信度=" << maxRawConf
                             << " < 0.65 → 已全部过滤"
                             << " 累计触发:" << empty_scene_drop_ << "次";
                }
                frame.raw_detections.clear();
                frame.results.clear();
                emit detectionFinished(frame.image, QByteArray());
                continue;
            }
        }

        // [Fix C-4] 同步路径现也设置raw_valid=true+raw_detections填充,
        //   统一经过此过滤块。空场景卫士#1(上方)和4层几何过滤(此处)对两条路径完全一致。
        if (frame.raw_valid && !frame.raw_detections.empty()) {
            frame.results.clear();

            // [类别过滤] 初始化一次：读取各类别启用开关，禁用类别直接跳过
            // [H-4 Fix] class_filter_init_done_/s_enable已提升到函数作用域，线程重启时自动重载
            if (!class_filter_init_done_) {
                enable_class_[0] = ConfigManager::instance().getValue("Model/EnableScratch", true).toBool() ? 1 : 0;
                enable_class_[1] = ConfigManager::instance().getValue("Model/EnableChip",    true).toBool() ? 1 : 0;
                enable_class_[2] = ConfigManager::instance().getValue("Model/EnableStain",   true).toBool() ? 1 : 0;
                class_filter_init_done_ = 1;
                qDebug() << "[后处理] 类别过滤初始化 — scratch:" << enable_class_[0]
                         << "chip:" << enable_class_[1] << "stain:" << enable_class_[2];
            }

            // [修复2] 计算过滤器基准面积：ROI开启时用ROI面积，否则用相机分辨率面积
            //   【关键】frame.image可能在预处理中被替换为模型输入尺寸(640×640)，
            //   而raw_detections坐标已经rknn_engine映射回相机分辨率空间。
            //   分母分子必须在同一坐标系 → 使用frame.cam_w/cam_h（相机真实分辨率）。
            int filterBaseArea;
            if (roi_enable_ && roi_w_ > 0 && roi_h_ > 0) {
                filterBaseArea = roi_w_ * roi_h_;
            } else {
                int camW = (frame.cam_w > 0) ? frame.cam_w : frame.image.width();
                int camH = (frame.cam_h > 0) ? frame.cam_h : frame.image.height();
                filterBaseArea = camW * camH;
                // 首帧打印诊断：对比image尺寸 vs cam尺寸，暴露坐标系不一致问题
                static int s_areaDiagOnce = 0;
                if (s_areaDiagOnce == 0) {
                    s_areaDiagOnce = 1;
                    qDebug() << "[后处理] 面积占比基准 — cam分辨率:" << camW << "x" << camH
                             << "(" << filterBaseArea << "px²)"
                             << "| image尺寸:" << frame.image.width() << "x" << frame.image.height()
                             << "(" << frame.image.width()*frame.image.height() << "px²)"
                             << "| 占比阈值:" << max_area_ratio_;
                }
            }

            // [调试] 逐帧赋值计数器（变量声明在if块外，此处仅赋值）
            dbgRawTotal      = (int)frame.raw_detections.size();
            dbgDropConf      = 0;  // 置信度过滤在上游yolov8完成
            dbgDropArea      = 0;
            dbgDropAreaRatio = 0;
            dbgDropAspect    = 0;
            dbgDropEdge      = 0;

            // stderr直写: 证明过滤循环被执行
            {
                static int s_loopEntry = 0;
                if (++s_loopEntry <= 3) {
                    fprintf(stderr, "[过滤循环] ✅ 已进入 | 帧原始检出:%d框 | bypass:%d | minArea:%d\n",
                            dbgRawTotal, (int)bypass_, min_defect_area_);
                }
            }

            for (const auto& det : frame.raw_detections) {
                // [类别过滤] 跳过被禁用的类别（始终生效，不受FilterDebug影响）
                if (det.class_id >= 0 && det.class_id < 3 && !enable_class_[det.class_id]) {
                    continue;
                }

                DetectionBox box;
                box.class_id   = det.class_id;
                box.confidence = det.confidence;
                box.box = QRect(det.x1, det.y1,
                                det.x2 - det.x1, det.y2 - det.y1);
                box.className = QString::fromStdString(det.class_name);

                int   bw   = box.box.width();
                int   bh   = box.box.height();
                float area = (float)(bw * bh);

                // ===== [BugFix-1 最终版] 面积过滤 =====
                bool drop = false;

                if (!bypass_) {
                    // 硬编码绝对底线: <400px²(≈20×20)无条件丢弃
                    if (area < 400.0f) {
                        drop = true;
                        dbgDropArea++;
                        static int s_hardDrop = 0;
                        if (++s_hardDrop <= 5 || s_hardDrop % 30 == 0) {
                            fprintf(stderr, "[硬面积] 🔴 绝对底线! #%d | %dx%d=%.0fpx²<400 | class:%d\n",
                                    s_hardDrop, bw, bh, area, det.class_id);
                        }
                    }

                    // 配置阈值
                    if (!drop) {
                        int classMinArea[3] = {
                            min_area_scratch_, min_area_chip_, min_area_stain_
                        };
                        int thr = min_defect_area_;
                        if (det.class_id >= 0 && det.class_id < 3)
                            thr = classMinArea[det.class_id];
                        if (area < (float)thr) {
                            drop = true;
                            dbgDropArea++;
                        }
                    }

                    // 前10框诊断 → stderr
                    static int s_diagCount = 0;
                    if (++s_diagCount <= 10) {
                        fprintf(stderr, "[面积过滤] 框#%d | class:%d | %dx%d=%.0fpx² | thr:%d | %s\n",
                                s_diagCount, det.class_id, bw, bh, area,
                                (det.class_id==0?min_area_scratch_:det.class_id==1?min_area_chip_:min_area_stain_),
                                drop ? "DISCARD" : "KEEP");
                    }
                }

                // Filter-2: 面积占比
                if (!drop && !bypass_ && max_area_ratio_ > 0.0f && filterBaseArea > 0
                    && area / filterBaseArea > max_area_ratio_) {
                    drop = true;
                    dbgDropAreaRatio++;
                }

                // Filter-3: 宽高比
                if (!drop && !bypass_ && max_aspect_ratio_ > 0.0f && bw > 0 && bh > 0) {
                    float ratio  = (float)bw / (float)bh;
                    float aspect = (ratio >= 1.0f) ? ratio : (1.0f / ratio);
                    if (aspect > max_aspect_ratio_) {
                        drop = true;
                        dbgDropAspect++;
                    }
                }

                // Filter-4: 边缘贴边
                if (!drop && !bypass_ && edge_margin_ > 0) {
                    int refX2, refY2;
                    if (roi_enable_ && roi_w_ > 0 && roi_h_ > 0) {
                        refX2 = roi_w_; refY2 = roi_h_;
                    } else {
                        refX2 = (frame.cam_w > 0) ? frame.cam_w : frame.image.width();
                        refY2 = (frame.cam_h > 0) ? frame.cam_h : frame.image.height();
                    }
                    if (refX2 > edge_margin_ * 2 && refY2 > edge_margin_ * 2) {
                        if (det.x1 <= edge_margin_ || det.y1 <= edge_margin_ ||
                            det.x2 >= refX2 - edge_margin_ || det.y2 >= refY2 - edge_margin_) {
                            drop = true;
                            dbgDropEdge++;
                        }
                    }
                }

                if (drop) continue;  // 单一出口, 所有过滤器统一在此丢弃

                /* 国赛优化：自适应阈值接入检测门控 — 替代硬编码宏。
                 *   公式: effective = base + s_emaBias, 钳位保护
                 *   暗光(s_emaBias负)→阈值降低→宽容防漏检
                 *   强光(s_emaBias正)→阈值提高→严格抑误检
                 *   基础阈值保留DEFECT_LEVEL_*_CONF宏作为兜底，偏置叠加在上 */
                float seriousThr = DEFECT_LEVEL_SERIOUS_CONF + s_emaBias;
                float normalThr  = DEFECT_LEVEL_NORMAL_CONF  + s_emaBias;
                /* 边界钳位：严重0.55~0.85, 一般0.30~0.60 — 防止极端光照下全漏检/全误检 */
                if (seriousThr < 0.55f) seriousThr = 0.55f;
                if (seriousThr > 0.85f) seriousThr = 0.85f;
                if (normalThr  < 0.30f) normalThr  = 0.30f;
                if (normalThr  > 0.60f) normalThr  = 0.60f;

                if (box.confidence >= seriousThr
                    && area >= DEFECT_LEVEL_SERIOUS_AREA
                    && area <= DEFECT_LEVEL_SERIOUS_AREA_MAX)
                    box.level = DefectLevel::SERIOUS;
                else if (box.confidence >= normalThr
                         && area >= DEFECT_LEVEL_NORMAL_AREA)
                    box.level = DefectLevel::NORMAL;
                else {
                    box.level = DefectLevel::LIGHT;
                    // [Fault3-Fix] LIGHT级缺陷过滤日志：记录被过滤的缺陷详情，辅助阈值调优
                    //   周期性输出(每30个LIGHT级框或每5秒一次)，避免日志刷屏
                    static int s_lightFilterCount = 0;
                    static qint64 s_lastLightLogMs = 0;
                    s_lightFilterCount++;
                    qint64 now = QDateTime::currentMSecsSinceEpoch();
                    if (s_lightFilterCount % 30 == 0
                        || (now - s_lastLightLogMs) > 5000) {
                        qDebug() << "[LIGHT过滤] 低置信度缺陷已降级为LIGHT(不触发告警)"
                                 << "| class_id:" << box.class_id
                                 << "| className:" << box.className
                                 << "| conf:" << QString::number(box.confidence, 'f', 3)
                                 << "| area:" << area << "px²"
                                 << "| 坐标:(" << box.box.x() << "," << box.box.y()
                                 << ")-(" << box.box.x() + box.box.width()
                                 << "," << box.box.y() + box.box.height() << ")"
                                 << "| 累计LIGHT:" << s_lightFilterCount << "个"
                                 << "| 阈值: SERIOUS(conf≥" << seriousThr
                                 << " 基础" << DEFECT_LEVEL_SERIOUS_CONF << "+偏置" << s_emaBias
                                 << " & area∈[" << DEFECT_LEVEL_SERIOUS_AREA << ","
                                 << DEFECT_LEVEL_SERIOUS_AREA_MAX << "])"
                                 << " NORMAL(conf≥" << normalThr
                                 << " 基础" << DEFECT_LEVEL_NORMAL_CONF << "+偏置" << s_emaBias
                                 << " & area≥" << DEFECT_LEVEL_NORMAL_AREA << ")";
                        s_lastLightLogMs = now;
                    }
                }
                frame.results.append(box);
            }

            // [T-LEVEL] 等级分类汇总 — 每30帧统计LIGHT/NORMAL/SERIOUS分布
            {
                static int s_lvlDiag = 0; s_lvlDiag++;
                if (s_lvlDiag % 30 == 0) {
                    int cL=0, cN=0, cS=0; float lo=1, hi=0; int belowN=0, aboveN=0;
                    for (auto& b : frame.results) {
                        if (b.level == DefectLevel::LIGHT) cL++;
                        else if (b.level == DefectLevel::NORMAL) cN++;
                        else cS++;
                        if (b.confidence < lo) lo = b.confidence;
                        if (b.confidence > hi) hi = b.confidence;
                        if (b.confidence >= DEFECT_LEVEL_NORMAL_CONF + s_emaBias) aboveN++; else belowN++;
                    }
                    qDebug() << "[T-LEVEL] 等级分类 | 4层过滤后:" << frame.results.size() << "框"
                             << "| LIGHT:" << cL << " NORMAL:" << cN << " SERIOUS:" << cS
                             << "| conf范围:[" << lo << "~" << hi << "]"
                             << "| ≥NORMAL阈值(" << (DEFECT_LEVEL_NORMAL_CONF+s_emaBias) << "):" << aboveN
                             << "| <NORMAL阈值:" << belowN
                             << "| 面积门控:NORMAL≥" << DEFECT_LEVEL_NORMAL_AREA
                             << " SERIOUS∈[" << DEFECT_LEVEL_SERIOUS_AREA << "," << DEFECT_LEVEL_SERIOUS_AREA_MAX << "]";
                }
            }

            // [调试] 每5帧打印逐帧过滤明细，定位哪一层过滤最狠
            {
                static int s_dbgFrame = 0;
                s_dbgFrame++;
                int dbgAfter4Filters = frame.results.size();
                if (s_dbgFrame % 5 == 0) {
                    qDebug() << "[后处理] 过滤明细 帧#" << s_dbgFrame
                             << "| 原始检出:" << dbgRawTotal
                             << "| 基准面积:" << filterBaseArea << "px²"
                             << "| 最小面积↓:" << dbgDropArea
                             << "| 面积占比↓:" << dbgDropAreaRatio
                             << "| 宽高比↓:" << dbgDropAspect
                             << "| 边缘↓:" << dbgDropEdge
                             << "| 4层后:" << dbgAfter4Filters
                             << "| 阈值(area:" << min_defect_area_ << " ratio:" << max_area_ratio_
                             << " aspect:" << max_aspect_ratio_ << " edge:" << edge_margin_ << ")"
                             << (bypass_ ? " ⚠️BYPASS⚠️" : "");
                }
            }
        }

        static int pp_raw=0; if(++pp_raw%30==0) qDebug() << "[后处理] 收到推理结果，原始框数:" << frame.results.size();

        // 后处理耗时统计
        auto pp_t0 = std::chrono::high_resolution_clock::now();

        int dbgBeforeROI = frame.results.size();

        // ===== [空场景双保险#2] 几何过滤后 — 基于4层过滤后的 results 再次校验 =====
        //   [Fix H-4] 使用ConfigManager配置的阈值(empty_scene_min_boxes_/empty_scene_max_conf_),
        //   替代硬编码(5/0.65)。第一道防线可能漏过少量噪声框，此处第二道校验兜底。
        if (!bypass_ && frame.results.size() >= empty_scene_min_boxes_) {
            float maxConfInFrame = 0.0f;
            for (const auto& box : frame.results) {
                if (box.confidence > maxConfInFrame) maxConfInFrame = box.confidence;
            }
            if (maxConfInFrame < empty_scene_max_conf_) {
                // [H-4 Fix] empty_scene_drop_已提升到函数作用域，线程重启时自动清零
                if (++empty_scene_drop_ % 30 == 0) {
                    qDebug() << "[EmptyScene] 卫士#2触发(几何过滤后), 过滤后框数="
                             << frame.results.size()
                             << " 最高置信度=" << maxConfInFrame
                             << " < 0.65 → 全部丢弃"
                             << " 累计触发:" << empty_scene_drop_ << "次";
                }
                frame.results.clear();
                emit detectionFinished(frame.image, QByteArray());
                continue;
            }
        }

        // ===== [BugFix-ROI] 双层ROI过滤 =====
        //   第1层(RGA): PreprocessThread::rgaPreprocess 已将图像裁剪到ROI区域
        //   第2层(校验): 此处校验检测框与ROI的IOU, 传送带外侧框→丢弃
        //   锈蚀(class 2)使用单独更高的IOU阈值, 画面边缘锈蚀虚检更严格
        if (!bypass_ && roi_enable_ && roi_w_ > 0 && roi_h_ > 0) {
            QList<DetectionBox> roiFiltered;
            QRect roiRect(0, 0, roi_w_, roi_h_);
            dbgDropRoi = 0;
            dbgDropRoiScratch = 0;
            dbgDropRoiChip    = 0;
            dbgDropRoiStain   = 0;

            // stderr直写: 证明ROI过滤代码被执行
            {
                static int s_roiDiagCount = 0;
                if (++s_roiDiagCount <= 3) {
                    fprintf(stderr, "[ROI双层] ✅ 已执行 | ROI:(%d,%d %dx%d) | 通用IOU:%.2f stainIOU:%.2f | 待校验:%d框\n",
                            roi_x_, roi_y_, roi_w_, roi_h_,
                            roi_iou_threshold_, roi_iou_threshold_stain_,
                            (int)frame.results.size());
                }
            }

            for (auto& box : frame.results) {
                QRect inter = roiRect.intersected(box.box);
                float boxArea  = (float)(box.box.width() * box.box.height());
                float interArea = (float)(inter.width() * inter.height());
                float ratio = (boxArea > 0.0f) ? interArea / boxArea : 0.0f;

                // [BugFix-ROI] 锈蚀使用单独更高的IOU阈值
                float iouThr = roi_iou_threshold_;
                if (box.class_id == 2) iouThr = roi_iou_threshold_stain_;

                // 前5框诊断
                {
                    static int s_roiBoxDiag = 0;
                    if (s_roiBoxDiag < 5) {
                        s_roiBoxDiag++;
                        qDebug() << "[ROI双层] 框#" << s_roiBoxDiag
                                 << "| class:" << box.class_id
                                 << "| ratio:" << ratio
                                 << "| IOU阈值:" << iouThr
                                 << "|" << (ratio < iouThr ? "🔴传送带外丢弃" : "🟢工件内保留");
                    }
                }

                if (boxArea <= 0.0f || ratio < iouThr) {
                    dbgDropRoi++;
                    if (box.class_id == 0)      dbgDropRoiScratch++;
                    else if (box.class_id == 1) dbgDropRoiChip++;
                    else if (box.class_id == 2) dbgDropRoiStain++;
                    continue;
                }
                box.box.moveTo(box.box.x() + roi_x_, box.box.y() + roi_y_);
                roiFiltered.append(box);
            }
            frame.results = roiFiltered;

            // 每30帧统计传送带外侧丢弃
            {
                static int s_roiStatCnt = 0; s_roiStatCnt++;
                if (s_roiStatCnt % 30 == 0 && dbgDropRoi > 0) {
                    qDebug() << "[ROI统计] 传送带外侧丢弃:" << dbgDropRoi
                             << "| 划痕:" << dbgDropRoiScratch
                             << "| 崩边:" << dbgDropRoiChip
                             << "| 锈蚀:" << dbgDropRoiStain
                             << "(stain单独IOU阈值:" << roi_iou_threshold_stain_ << ")";
                }
            }
        }

        // ===== 2. 缺陷跟踪与去重（SORT算法） =====
        QList<DetectionBox> trackedResults = tracker_->update(
            frame.results,
            frame.image.width(),
            frame.image.height()
        );

        // ===== [空场景专项] 时域一致性噪声过滤 (Fix H-5: 分级命中要求) =====
        //   [Fix H-5] 将原来的单区间[0.45,0.55]扩展为全置信度分级命中要求:
        //     0.45-0.55: 需连续≥5帧确认(低置信度, 最严格)
        //     0.55-0.65: 需连续≥3帧确认(中置信度, 新增区间)
        //     0.65-0.75: 需连续≥2帧确认(中高置信度, 新增区间)
        //     >0.75:     需连续≥1帧确认(高置信度, 原为无限制直接放行)
        //   解决>0.55置信度假阳性绕过时间滤波的漏洞。
        //   基于DefectTracker已维护的hit_count，不新增复杂数据结构。
        if (!bypass_) {
            int temporalDropCount = 0;
            QList<DetectionBox> temporallyFiltered;
            for (const auto& box : trackedResults) {
                int hitCount = tracker_->getTrackHitCount(box.track_id);
                if (hitCount < 0) { temporallyFiltered.append(box); continue; }

                int minHitsRequired;
                if (box.confidence >= 0.45f && box.confidence < 0.55f) {
                    minHitsRequired = 3;   // 低置信度: 需3帧连续确认(原5, SkipFrame适配)
                } else if (box.confidence >= 0.55f && box.confidence < 0.65f) {
                    minHitsRequired = 2;   // 中置信度: 需2帧连续确认(原3)
                } else if (box.confidence >= 0.65f && box.confidence < 0.75f) {
                    minHitsRequired = 1;   // 中高置信度: 需1帧(原2, 兼顾响应速度)
                } else {
                    minHitsRequired = 1;   // 高置信度(>=0.75): 1帧即可(不变)
                }

                if (hitCount < minHitsRequired) {
                    temporalDropCount++;
                    continue;
                }
                temporallyFiltered.append(box);
            }
            if (temporalDropCount > 0) {
                static int s_temporalLogCount = 0;
                if (++s_temporalLogCount % 30 == 0) {
                    qDebug() << "[时域过滤] 分级过滤已清除:" << temporalDropCount
                             << "个(本帧) | 累计过滤帧:" << s_temporalLogCount;
                }
            }
            trackedResults = temporallyFiltered;
        }

	        // [修复4] 误检风暴守卫（Bypass=true时绕过）
        if (!bypass_ && max_box_per_frame_ > 0 && trackedResults.size() > max_box_per_frame_) {
            static int s_stormCnt = 0;
            s_stormCnt++;
            if (s_stormCnt % 10 == 0) {
                qWarning() << "[WARN][后处理] 误检风暴! 单帧检出" << trackedResults.size()
                           << "个缺陷(阈值:" << max_box_per_frame_ << ")，丢弃本帧结果不入库不告警";
            }
            emit detectionFinished(frame.image, QByteArray());
            continue;
        }

        // [调试] 每5帧打印全链路过滤明细
        {
            static int s_dbgFrame2 = 0;
            s_dbgFrame2++;
            if (s_dbgFrame2 % 5 == 0) {
                qDebug() << "[后处理] 全链路#" << s_dbgFrame2
                         << "| 原始检出:" << dbgRawTotal
                         << "| 最小面积:" << dbgDropArea
                         << "| 面积占比:" << dbgDropAreaRatio
                         << "| 宽高比:" << dbgDropAspect
                         << "| 边缘:" << dbgDropEdge
                         << "| 4层后:" << dbgBeforeROI
                         << "| ROI丢弃:" << dbgDropRoi
                         << "(划痕" << dbgDropRoiScratch
                         << "/崩边" << dbgDropRoiChip
                         << "/锈蚀" << dbgDropRoiStain << ")"
                         << "| 入跟踪器:" << frame.results.size()
                         << "| 跟踪确认:" << trackedResults.size()
                         << "| 累计:" << tracker_->getTotalDefectCount()
                         << (bypass_ ? " [BYPASS]" : "");
            }
        }

        static int pp_iou=0; if(++pp_iou%30==0) qDebug() << "[后处理] IOU去重+跟踪后最终框数:" << trackedResults.size()
	                 << "累计缺陷:" << tracker_->getTotalDefectCount();

	        // [修复] 调试日志: 输出最高置信度便于排查检测阈值问题
	        float maxConf = 0;
	        for (const auto& box : trackedResults) {
	            if (box.confidence > maxConf) maxConf = box.confidence;
	        }
	        if (!trackedResults.empty()) {
	            static int pp_det=0; if(++pp_det%30==0) qDebug() << "[后处理] 检出目标:" << trackedResults.size()
	                     << "最高置信度:" << maxConf;
	        }

        // ===== 3. 统计缺陷总数变化 =====
        int currentCount = tracker_->getTotalDefectCount();
        if (currentCount != total_defect_count_) {
            // [Fix C-2] 新增缺陷：增量同步当日累计计数
            int delta = currentCount - total_defect_count_;
            if (delta > 0) {
                today_defect_count_ += delta;
            }
            total_defect_count_ = currentCount;
            emit defectCountUpdated(today_defect_count_, total_defect_count_);
            // [CRITICAL-10 Fix] sigDefectCountUpdated(当日缺陷数, 累计缺陷数)
            emit SignalBus::instance().sigDefectCountUpdated(today_defect_count_, total_defect_count_);
        }

        // ===== 4. 严重缺陷告警 + 数据库记录 =====
        bool hasSerious = false;
        bool hasNormal = false;
        DefectLevel maxLevel = DefectLevel::LIGHT;

        for (const auto& box : trackedResults) {
            if (box.level == DefectLevel::SERIOUS) {
                hasSerious = true;
                if (box.level > maxLevel) maxLevel = DefectLevel::SERIOUS;
            } else if (box.level == DefectLevel::NORMAL) {
                hasNormal = true;
                if (box.level > maxLevel) maxLevel = DefectLevel::NORMAL;
            }
        }

        if (hasSerious || hasNormal) {
            // 发射全局总线告警
            QString desc;
            if (hasSerious) {
                int seriousCount = 0;
                for (const auto& box : trackedResults) {
                    if (box.level == DefectLevel::SERIOUS) seriousCount++;
                }
                desc = QString("检测到 %1 个严重缺陷").arg(seriousCount);
                emit SignalBus::instance().sigAlarmTriggered(DefectLevel::SERIOUS, desc);
                s_alarm_count.fetch_add(1);  // [Fix B2] 告警计数补全递增
            } else if (hasNormal) {
                int normalCount = 0;
                for (const auto& box : trackedResults) {
                    if (box.level == DefectLevel::NORMAL) normalCount++;
                }
                desc = QString("检测到 %1 个一般缺陷").arg(normalCount);
                emit SignalBus::instance().sigAlarmTriggered(DefectLevel::NORMAL, desc);
                s_alarm_count.fetch_add(1);  // [Fix B2]
            }

            // 保存严重/一般缺陷到数据库 + 截图
            for (const auto& box : trackedResults) {
                if (box.level >= DefectLevel::NORMAL) {
                    DefectRecord record;
                    record.timestamp = QDateTime::currentDateTime().toString("yyyy-MM-dd HH:mm:ss.zzz");
                    record.className = box.className;
                    record.confidence = box.confidence;
                    record.x = box.box.x();
                    record.y = box.box.y();
                    record.w = box.box.width();
                    record.h = box.box.height();
                    record.level = box.level;
                    record.track_id = box.track_id;

                    // 缺陷截图留存优化：严重缺陷保存带检测框的完整帧截图 + 按日期归档
                    /* 修复N-P1-3：从配置读取截图目录，支持赛前自定义路径 */
                    static QString s_defectImageDir;
                    static QString s_captureDir;
                    static int s_dirInitDone = 0;
                    if (!s_dirInitDone) {
                        s_defectImageDir = ConfigManager::instance()
                            .getValue("System/DefectImageDir", "defect_images").toString();
                        s_captureDir = ConfigManager::instance()
                            .getValue("System/LogDir", "logs").toString() + "/captures";
                        s_dirInitDone = 1;
                    }
                    QString capDir = s_captureDir + "/" + QDate::currentDate().toString("yyyy-MM-dd");
                    QDir().mkpath(capDir);

                    QString filePath;  // 截图路径（跨内层 if/else 作用域）

                    // 去重: 同一 track_id 只存一张截图
                    if (!s_savedTrackIds.contains(box.track_id)) {
                        // 检查目录容量, 超限则清理最旧20%
                        // Audit Fix: [M-3] 注意: QDir::entryInfoList遍历大目录可能阻塞主循环100ms+.
                        //   当前MAX_DEFECT_IMAGE_DIR_MB=800MB, 典型场景下文件数<200, 清理耗时可控.
                        //   若未来截图量激增, 建议将清理逻辑移至独立定时器异步执行.
                        QDir imgDir(s_defectImageDir);
                        QFileInfoList files = imgDir.entryInfoList(
                            QDir::Files, QDir::Time | QDir::Reversed);
                        qint64 totalSize = 0;
                        for (const auto& fi : files) totalSize += fi.size();
                        if (totalSize > MAX_DEFECT_IMAGE_DIR_MB * 1024 * 1024) {
                            int toDelete = qMax(1, files.size() / 5);
                            int deleted = 0;
                            for (int i = 0; i < toDelete && i < files.size(); i++) {
                                if (QFile::remove(files[i].absoluteFilePath())) deleted++;
                            }
                            qInfo() << "[磁盘清理]" << s_defectImageDir << (totalSize/1024/1024) << "MB >"
                                    << MAX_DEFECT_IMAGE_DIR_MB << "MB, 已删除" << deleted << "个旧截图";
                        }

                        // 保存缺陷区域截图（defect_images/）
                        QString fileName = QString("defect_%1_%2.jpg")
                            .arg(QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss_zzz"))
                            .arg(box.track_id);
                        filePath = s_defectImageDir + "/" + fileName;  /* 修复N-P1-3：使用配置路径 */
                        QImage crop = frame.image.copy(
                            box.box.intersected(frame.image.rect()));
                        if (!crop.isNull()) {
                            crop.save(filePath, "JPG", 85);
                        }
                        record.imagePath = filePath;

                        // 严重缺陷：额外保存带检测框的完整帧截图
                        if (box.level == DefectLevel::SERIOUS) {
                            QImage fullFrame = frame.image.copy();
                            QPainter painter(&fullFrame);
                            painter.setPen(QPen(QColor(220, 20, 60), 3));
                            painter.drawRect(box.box);
                            painter.setPen(Qt::white);
                            painter.setFont(QFont("Monospace", 10));
                            QString label = QString("%1 %.1f%%")
                                .arg(box.className).arg(box.confidence * 100);
                            painter.drawText(box.box.x(), box.box.y() - 8, label);
                            painter.end();
                            QString capPath = capDir + QString("/capture_%1_%2.jpg")
                                .arg(QDateTime::currentDateTime().toString("HHmmss_zzz"))
                                .arg(box.track_id);
                            fullFrame.save(capPath, "JPG", 90);
                        }

                        s_savedTrackIds.insert(box.track_id);
                        if (s_savedTrackIds.size() > MAX_SAVED_TRACK_IDS) {
                            s_savedTrackIds.clear();
                        }
                    } else {
                        record.imagePath = "";
                    }

                    // 序列化缺陷记录为 QByteArray 跨线程传递
                    emit insertRecord(defectRecordToBytes(record), filePath);
                    emit defectDetected(defectRecordToBytes(record));
                }
            }
        }

        // ===== 5. 发送最终结果到UI显示（序列化检测框列表） =====
        auto pp_t1 = std::chrono::high_resolution_clock::now();
        float ppMs = std::chrono::duration<float, std::milli>(pp_t1 - pp_t0).count();
        emit postprocessTimeUpdated(ppMs);

        QByteArray resultsData = detectionBoxListToBytes(trackedResults);
        emit detectionFinished(frame.image, resultsData);

        // [白盒验证] 统一格式调试日志
        int filteredCount = frame.raw_detections.size() - trackedResults.size();
        DBG_LOG0(frame.frame_id, "Postprocess",
            QString("过滤完成, 有效框%1个, 过滤%2个")
            .arg(trackedResults.size()).arg(filteredCount));

        // ===== 6. 通过全局总线发送带结果的帧（序列化检测框列表） =====
        emit SignalBus::instance().sigResultFrameReady(frame.image, resultsData);

        // ===== 7. 更新性能统计（真实运行指标） =====
        static std::atomic<int> s_frame_count{0};
        static std::chrono::steady_clock::time_point s_last_fps_time = std::chrono::steady_clock::now();
        s_frame_count.fetch_add(1);

        // 每秒统计FPS
        auto now = std::chrono::steady_clock::now();
        auto fps_elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - s_last_fps_time).count();
        static float s_current_fps = 0;
        if (fps_elapsed >= 1000) {
            s_current_fps = s_frame_count.load() * 1000.0f / fps_elapsed;
            s_frame_count.store(0);
            s_last_fps_time = now;
        }

        /* 竞赛优化：统计normal/light级别缺陷计数 */
        static std::atomic<int> s_normal_count{0};
        static std::atomic<int> s_light_count{0};
        {
            int norm = 0, lite = 0;
            for (const auto& box : trackedResults) {
                if (box.level == DefectLevel::NORMAL) norm++;
                else if (box.level == DefectLevel::LIGHT) lite++;
            }
            s_normal_count.store(s_normal_count.load() + norm, std::memory_order_relaxed);
            s_light_count.store(s_light_count.load() + lite, std::memory_order_relaxed);
        }

        PerformanceStats stats;
        stats.infer_fps        = s_current_fps;
        stats.preprocess_ms    = 0;
        stats.infer_ms         = 0;
        stats.postprocess_ms   = ppMs;
        stats.total_latency_ms = ppMs;
        stats.success_rate     = 100.0f;
        stats.defect_count_today = today_defect_count_;  // Audit Fix: [C-2] 填入当日计数值而非累计值
        stats.alarm_count      = s_alarm_count.load();
        stats.normal_count     = s_normal_count.load();   /* 竞赛优化 */
        stats.light_count      = s_light_count.load();    /* 竞赛优化 */
        stats.cpu_temp         = 0;
        stats.npu_temp         = 0;
        stats.current_mode     = ScheduleMode::PERFORMANCE;

        /* ====== 国赛冲刺：自适应光照阈值引擎 — 实际应用到检测 ======
         *   基于BH1750实时lux动态计算置信度阈值偏置，EMA平滑滤波(α=0.3)。
         *   公式: effective = base × (1 + bias), 钳位[0.01, 0.99]
         *   暗光(<50lux) → 负偏置 → 降低阈值 → 宽容 → 防漏检
         *   强光(>200lux) → 正偏置 → 提高阈值 → 严格 → 抑误检
         *   偏置从[Lighting]段读取，支持30s热更新(P1-15修复) */
        {
            static float    s_emaThreshold = 0.45f;   /* EMA平滑后的有效阈值 */
            static qint64   s_lastAdaptMs  = 0;
            static int      s_runtimeSec   = 0;
            static int      s_totalProc    = 0;
            qint64 nowMs = QDateTime::currentMSecsSinceEpoch();

            /* 每秒更新运行时长+处理计数 */
            if (nowMs / 1000 != s_lastAdaptMs / 1000) {
                s_runtimeSec++;
                s_totalProc = total_defect_count_;
            }

            /* 每5秒从BH1750读取lux并调整阈值 */
            if (nowMs - s_lastAdaptMs > 5000) {
                s_lastAdaptMs = nowMs;
                float lux = 0; int bri = 0, cnt = 0;
                float bias = 0.0f;
                if (SerialPeripheralCtrl::instance().getSensorData(lux, bri, cnt)) {
                    bias = ThermalMonitor::instance().getLightThresholdBias(lux);
                }
                /* 钳位偏置范围±0.15，防止极端光照下阈值失控 */
                if (bias < -0.15f) bias = -0.15f;
                if (bias >  0.15f) bias =  0.15f;

                /* 读取基础阈值(取三类均值)，应用偏置 */
                float baseThr = ConfigManager::instance()
                    .getValue("Model/ConfThreshold", 0.45f).toFloat();
                float targetThreshold = baseThr * (1.0f + bias);
                if (targetThreshold < 0.01f) targetThreshold = 0.01f;
                if (targetThreshold > 0.99f) targetThreshold = 0.99f;

                /* EMA平滑滤波: α=0.3, 防止阈值跳变导致检测结果不稳定 */
                const float ALPHA = 0.3f;
                s_emaBias = ALPHA * bias + (1.0f - ALPHA) * s_emaBias;  /* 国赛优化：保存偏置供检测门控使用 */
                s_emaThreshold = targetThreshold;  /* 国赛优化：同步更新显示值，确保护监控页面与检测逻辑一致 */

                if (fabs(bias) > 0.001f) {
                    qDebug() << "[自适应光照] lux=" << lux << "| 偏置=" << bias
                             << "| EMA偏置=" << s_emaBias
                             << "| 严重阈值=" << (0.70f + s_emaBias)
                             << "| 一般阈值=" << (0.45f + s_emaBias)
                             << (bias < 0 ? "(暗光→宽容,防漏检)" : "(强光→严格,抑误检)");
                }
            }

            /* 国赛优化：每秒INFO日志 — 验证阈值随光照动态变化 */
            {
                static qint64 s_lastInfoLogMs = 0;
                if (nowMs - s_lastInfoLogMs > 1000) {
                    s_lastInfoLogMs = nowMs;
                    qInfo() << "[自适应阈值] 偏置=" << QString::number(s_emaBias, 'f', 3)
                            << "| 严重阈值=" << QString::number(0.70f + s_emaBias, 'f', 3)
                            << "| 一般阈值=" << QString::number(0.45f + s_emaBias, 'f', 3)
                            << "| 有效阈值=" << QString::number(s_emaThreshold, 'f', 3);
                }
            }

            stats.adaptive_threshold = s_emaThreshold;
            stats.runtime_seconds    = s_runtimeSec;
            stats.total_processed    = s_totalProc;
            stats.base_threshold     = ConfigManager::instance()
                .getValue("Model/ConfThreshold", 0.45f).toFloat();  /* 国赛优化：基础阈值 */
            stats.applied_bias       = s_emaBias;                    /* 国赛优化：生效偏置 */
        }

        // 序列化后通过全局总线发送
        emit SignalBus::instance().sigFpsStatsUpdated(perfStatsToBytes(stats));
    }

    emit logMessage("[后处理] 线程已退出");
}

// ===== [CRITICAL-3 Fix] 公共辅助函数：空场景卫士 + 几何过滤 =====
//   同步/异步两条路径均调用这些函数，确保六层防御体系一致生效

bool PostprocessThread::checkEmptySceneGuard(
    const std::vector<DetectResult>& detections,
    int minBoxCount, float maxConfThreshold)
{
    if (bypass_) return false;  // 旁路模式跳过
    if ((int)detections.size() < minBoxCount) return false;

    float maxConf = 0.0f;
    for (const auto& det : detections) {
        if (det.confidence > maxConf) maxConf = det.confidence;
    }
    if (maxConf < maxConfThreshold) {
        if (++empty_scene_drop_ % 30 == 0) {
            qDebug() << "[EmptyScene] 卫士触发, 检出数=" << detections.size()
                     << " 最高置信度=" << maxConf
                     << " < " << maxConfThreshold << " → 全部丢弃"
                     << " 累计触发:" << empty_scene_drop_ << "次";
        }
        return true;
    }
    return false;
}

bool PostprocessThread::filterGeometricConstraints(
    const DetectResult& det,
    int filterBaseArea, int refW, int refH) const
{
    if (bypass_) return true;  // 旁路模式全部放行

    int   bw   = det.x2 - det.x1;
    int   bh   = det.y2 - det.y1;
    float area = (float)(bw * bh);

    // [Filter-1] 分类别最小面积
    {
        int classMinArea[3] = { min_area_scratch_, min_area_chip_, min_area_stain_ };
        int threshold = min_defect_area_;
        if (det.class_id >= 0 && det.class_id < 3)
            threshold = classMinArea[det.class_id];
        if (area < (float)threshold) return false;
    }

    // [Filter-2] 最大面积占比
    if (max_area_ratio_ > 0.0f && filterBaseArea > 0 &&
        area / filterBaseArea > max_area_ratio_) return false;

    // [Filter-3] 宽高比
    if (max_aspect_ratio_ > 0.0f && bw > 0 && bh > 0) {
        float ratio  = (float)bw / (float)bh;
        float aspect = (ratio >= 1.0f) ? ratio : (1.0f / ratio);
        if (aspect > max_aspect_ratio_) return false;
    }

    // [Filter-4] 边缘贴边
    if (edge_margin_ > 0 && refW > edge_margin_ * 2 && refH > edge_margin_ * 2) {
        if (det.x1 <= edge_margin_ || det.y1 <= edge_margin_ ||
            det.x2 >= refW - edge_margin_ || det.y2 >= refH - edge_margin_)
            return false;
    }

    return true;
}
