#ifndef POSTPROCESS_THREAD_H
#define POSTPROCESS_THREAD_H

// =====================================================================
// postprocess_thread.h — 后处理线程（Layer 2 业务层，含 Q_OBJECT）
//
// 本文件所有业务成员均为裸指针，故仅需前置声明即可满足 C++ 类型完整性。
// Q_OBJECT 信号参数统一使用 QByteArray 序列化字节流。
// =====================================================================

#include <QThread>
#include <QImage>
#include <QByteArray>
#include <QAtomicInt>
#include <vector>       // [CRITICAL-3] std::vector用于空场景卫士函数签名

// 前置声明（指针成员仅需前置声明，完整定义在 .cpp 中引入）
template<typename T> class SharedBuffer;
struct FramePackage;
struct DetectionBox;
struct DefectRecord;
struct DetectResult;   // [BuildFix] 前置声明替代yolov8.h中的object_detect_result
class DefectTracker;

// 后处理线程：坐标映射 + 缺陷跟踪 + 去重计数
class PostprocessThread : public QThread {
    Q_OBJECT
public:
    explicit PostprocessThread(QObject *parent = nullptr);
    ~PostprocessThread() override;

    void stop();

    // 设置输入缓冲区（连接推理线程输出）
    void setInputBuffer(SharedBuffer<FramePackage>* inputBuffer);

    // 设置ROI配置（接收序列化字节流，反序列化在 .cpp 内完成）
    void setROIConfig(const QByteArray& roiData);

    // 获取跟踪器
    DefectTracker* getTracker() { return tracker_; }

    // [Fix] 工件到位门控：STM32确认工件到位时置true，无工件时仅透传图像
    void setWorkpiecePresent(bool present);

signals:
    void detectionFinished(const QImage& frame, const QByteArray& resultsData);
    // [CRITICAL-10 Fix] 扩展信号: 当日缺陷数 + 累计缺陷数（原仅totalCount，UI当日值显示为累计值）
    void defectCountUpdated(int todayCount, int totalCount);
    void defectDetected(const QByteArray& recordData);
    void insertRecord(const QByteArray& recordData, const QString& imagePath);
    void logMessage(const QString& msg);
    void postprocessTimeUpdated(float ms);

protected:
    void run() override;

private:
    QAtomicInt running_{0};
    SharedBuffer<FramePackage>* input_buffer_ = nullptr;

    // 裸指针 — 前置声明足够，new/delete 在 .cpp
    DefectTracker* tracker_ = nullptr;

    // ROI 配置字段（展平存储，避免在头文件引入 ROIConfig 完整定义）
    bool roi_enable_ = false;
    int roi_x_ = 0, roi_y_ = 0, roi_w_ = 0, roi_h_ = 0;

    int total_defect_count_ = 0;
    int today_defect_count_ = 0;  // [Fix C-2] 当日缺陷计数（跨工件不重置，程序启动时清零）

    // [Fix] 工件到位门控标志（原子变量，跨线程安全读写）
    //  默认=1(常开)：STM32未集成时自由运行模式持续检测
    //  STM32集成后由WorkpieceStateMachine::setWorkpiecePresent()动态控制
    QAtomicInt workpiece_present_{1};

    // ===== [CRITICAL-3] 几何过滤 + 空场景卫士公共函数 =====
    //   同步/异步两条路径共用，确保调试切换模式时六层防御体系完整生效

    /** @brief 空场景卫士：检测是否为无工件的空背景画面
     *  @param detections 检测框列表（raw_detections或results）
     *  @param minBoxCount 触发阈值: 框数≥此值才进入检查（默认5）
     *  @param maxConfThreshold 最高置信度低于此值判定为空场景（默认0.65）
     *  @return true=空场景(应丢弃全部框), false=正常场景
     */
    bool checkEmptySceneGuard(const std::vector<DetectResult>& detections,
                              int minBoxCount = 5, float maxConfThreshold = 0.65f);

    /** @brief 4层几何特征过滤器
     *  @param det      单个检测框（坐标已映射到相机空间）
     *  @param filterBaseArea 基准面积(px²): ROI面积或全帧面积
     *  @param refW/RrefH   参考边界宽高(用于边缘贴边过滤)
     *  @return true=保留, false=丢弃
     */
    bool filterGeometricConstraints(const DetectResult& det,
                                    int filterBaseArea, int refW, int refH) const;

    // ===== [CRITICAL-9] 业务状态变量 → 类成员，消除static跨重启残留 =====
    //   原static局部变量在线程restart后不会清零，改为成员后在run()入口统一重置
    int  min_defect_area_   = 0;
    float max_area_ratio_   = 0.0f;
    float max_aspect_ratio_ = 0.0f;
    int  edge_margin_       = 0;
    int  max_box_per_frame_ = 0;
    bool bypass_            = false;
    float roi_iou_threshold_ = 0.65f;
    // [BugFix-ROI] 锈蚀单独ROI-IOU阈值: 传送带边缘锈蚀虚检更严格
    float roi_iou_threshold_stain_ = 0.65f;
    int  filter_init_done_  = 0;
    int  class_filter_init_done_ = 0;
    int  enable_class_[3]   = {1, 1, 1};
    int  empty_scene_drop_  = 0;
    // [Fix H-4] 空场景卫士可配置阈值(从ConfigManager读取, 默认3/0.62替代硬编码5/0.65)
    int   empty_scene_min_boxes_ = 3;
    float empty_scene_max_conf_  = 0.62f;
    // [BugFix-1] 分类别最小面积阈值
    //   划痕(0): 1500 细长缺陷需宽容  崩边(1)/锈蚀(2): 600 细小缺陷确保检出
    int   min_area_scratch_ = 1500;
    int   min_area_chip_    = 600;
    int   min_area_stain_   = 600;
};

#endif // POSTPROCESS_THREAD_H
