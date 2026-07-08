#ifndef DEFECT_TRACKER_H
#define DEFECT_TRACKER_H

#include <vector>
#include <QRect>
#include "common/data_structs.h"

// 跟踪的缺陷目标
struct TrackedTarget {
    int id;
    QRect box;
    float confidence;
    int class_id;
    QString class_name;
    int lost_frame = 0;    // 丢失帧数
    int hit_count = 0;     // 连续检测到的帧数
    bool counted = false;   // 是否已计数
    DefectLevel level = DefectLevel::LIGHT;  /* 国赛冲刺：保留上游传入的等级，不覆写 */
};

// 简化版SORT缺陷跟踪器（IOU匹配+帧计数去重）
class DefectTracker {
public:
    DefectTracker();
    ~DefectTracker();

    // 更新跟踪结果，输入当前帧检测框，输出带跟踪ID的结果
    QList<DetectionBox> update(const QList<DetectionBox>& detections, int frameWidth, int frameHeight);

    // 获取累计去重后的缺陷总数
    int getTotalDefectCount() const { return total_count_; }

    // [P0-Fault2-Fix] 获取分类别缺陷计数（按class_id: 0=scratch, 1=chip, 2=stain）
    int getClassCount(int classId) const {
        return (classId >= 0 && classId < 3) ? class_counts_[classId] : 0;
    }

    // 重置跟踪器
    void reset();

    // 设置参数
    void setMaxLostFrames(int frames) { max_lost_frames_ = frames; }
    void setMinHitFrames(int frames) { min_hit_frames_ = frames; }
    void setIouThreshold(float threshold) { iou_threshold_ = threshold; }

    // [Fault3-Fix] 最大消失帧数：缺陷跟踪框连续消失超过此帧数→从跟踪列表移除
    //   默认3帧（≈200ms@15fps），比max_lost_frames_(10帧)更严格，用于快速清除单帧噪声
    void setMaxDisappearFrames(int frames) { max_disappear_frames_ = frames; }
    int  maxDisappearFrames() const { return max_disappear_frames_; }

    // [空场景专项] 查询指定track_id的连续命中帧数，用于时域一致性噪声过滤
    //   返回 -1 表示track_id不存在（已被清除或从未创建）
    int getTrackHitCount(int track_id) const;

private:
    // 计算IOU
    float calculateIou(const QRect& a, const QRect& b) const;

    // 匈牙利匹配简化版：贪心IOU匹配
    std::vector<std::pair<int, int>> matchDetections(
        const QList<DetectionBox>& detections,
        const std::vector<TrackedTarget>& tracks
    ) const;

    std::vector<TrackedTarget> tracks_;
    int next_id_ = 0;
    int total_count_ = 0;

    // [P0-Fault2-Fix] 分类别缺陷计数: 按class_id索引 0=scratch 1=chip 2=stain
    int class_counts_[3] = {0, 0, 0};

    // 参数
    int max_lost_frames_ = 10;         // 最多丢失帧数（软上限，确认后的track宽容）
    int max_disappear_frames_ = 3;     // [Fault3-Fix] 最大消失帧数（严格上限，快速清除噪声）
    int min_hit_frames_ = 3;           // 最少连续命中帧数才计数（防抖）
    float iou_threshold_ = 0.3f;       // IOU匹配阈值
};

#endif // DEFECT_TRACKER_H