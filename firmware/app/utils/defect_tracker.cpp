#include "defect_tracker.h"
#include <algorithm>
#include <set>
#include <QDebug>     // [BuildFix] 编译错误修复: qDebug()需要QDebug完整类型(非仅前向声明)

DefectTracker::DefectTracker() {}

DefectTracker::~DefectTracker() {}

void DefectTracker::reset() {
    tracks_.clear();
    next_id_ = 0;
    total_count_ = 0;
    // [P0-Fault2-Fix] 重置分类别计数器
    for (int i = 0; i < 3; i++) class_counts_[i] = 0;
}

float DefectTracker::calculateIou(const QRect& a, const QRect& b) const {
    int x1 = std::max(a.x(), b.x());
    int y1 = std::max(a.y(), b.y());
    int x2 = std::min(a.x() + a.width(), b.x() + b.width());
    int y2 = std::min(a.y() + a.height(), b.y() + b.height());

    int w = std::max(0, x2 - x1);
    int h = std::max(0, y2 - y1);
    float inter = w * h;

    float area_a = a.width() * a.height();
    float area_b = b.width() * b.height();
    float union_area = area_a + area_b - inter;

    return union_area <= 0 ? 0.0f : inter / union_area;
}

std::vector<std::pair<int, int>> DefectTracker::matchDetections(
    const QList<DetectionBox>& detections,
    const std::vector<TrackedTarget>& tracks
) const {
    std::vector<std::pair<float, std::pair<int, int>>> iou_pairs;

    // 计算所有检测框和跟踪框的IOU
    for (size_t i = 0; i < tracks.size(); i++) {
        for (int j = 0; j < detections.size(); j++) {
            // 只匹配同类别
            if (tracks[i].class_id != detections[j].class_id) continue;

            float iou = calculateIou(tracks[i].box, detections[j].box);
            if (iou > iou_threshold_) {
                iou_pairs.push_back({iou, {i, j}});
            }
        }
    }

    // 按IOU降序排序
    std::sort(iou_pairs.begin(), iou_pairs.end(), [](const auto& a, const auto& b) {
        return a.first > b.first;
    });

    // 贪心匹配
    std::set<int> used_tracks;
    std::set<int> used_dets;
    std::vector<std::pair<int, int>> matches;

    for (const auto& p : iou_pairs) {
        int track_idx = p.second.first;
        int det_idx = p.second.second;
        if (used_tracks.count(track_idx) || used_dets.count(det_idx)) continue;

        matches.push_back({track_idx, det_idx});
        used_tracks.insert(track_idx);
        used_dets.insert(det_idx);
    }

    return matches;
}

// [空场景专项] 查询指定track_id的连续命中帧数，用于时域一致性噪声过滤
//   返回 -1 表示track_id不存在（已被清除或从未创建）
int DefectTracker::getTrackHitCount(int track_id) const {
    for (const auto& track : tracks_) {
        if (track.id == track_id) {
            return track.hit_count;
        }
    }
    return -1;
}

QList<DetectionBox> DefectTracker::update(
    const QList<DetectionBox>& detections,
    int frameWidth,
    int frameHeight
) {
    // Audit Fix: [M-1] frameWidth/frameHeight参数保留用于未来的边框校验(如越界检测),
    //   当前IOU跟踪不需要边界信息,使用Q_UNUSED消除编译器警告.
    Q_UNUSED(frameWidth)
    Q_UNUSED(frameHeight)

    QList<DetectionBox> result;

    // [T-TRACK] 跟踪器入口 — 每10帧打印输入框数量
    {
        static int s_trkEntry = 0; s_trkEntry++;
        if (s_trkEntry % 10 == 0) {
            qDebug() << "[T-TRACK] 跟踪器入口 | 输入:" << detections.size() << "框"
                     << "| 活跃track:" << tracks_.size()
                     << "| min_hit:" << min_hit_frames_
                     << "| max_disappear:" << max_disappear_frames_
                     << "| iou:" << iou_threshold_;
        }
    }

    // 1. 匹配检测框和跟踪框（主匹配：使用配置的IOU阈值）
    auto matches = matchDetections(detections, tracks_);

    std::vector<bool> matched_track(tracks_.size(), false);
    std::vector<bool> matched_det(detections.size(), false);

    // 标记主匹配结果
    for (const auto& m : matches) {
        matched_track[m.first] = true;
        matched_det[m.second] = true;
    }

    // [Fix C-8] IOU二次校验: 已确认的track短暂消失1帧时，
    //   用宽松阈值(原阈值×0.7)重新匹配未配对的detection，避免ID跳变。
    //   场景: 模型对同一目标漏检1帧 → 第2帧检出时若IOU处于边界，
    //   贪心匹配可能将其分配给错误的track → 原track的ID丢失 → 新ID产生。
    {
        const float RELAXED_IOU_RATIO = 0.7f;  // 宽松阈值=原阈值×0.7
        const float relaxedIou = iou_threshold_ * RELAXED_IOU_RATIO;
        static int s_reacquisitionCount = 0;

        for (size_t ti = 0; ti < tracks_.size(); ti++) {
            // 仅处理: 已确认 + 仅丢失1帧 + 主匹配未配对
            if (!tracks_[ti].counted || tracks_[ti].lost_frame != 1 || matched_track[ti]) continue;

            float bestIou = relaxedIou;
            int   bestDet = -1;
            for (int di = 0; di < detections.size(); di++) {
                if (matched_det[di]) continue;
                if (tracks_[ti].class_id != detections[di].class_id) continue;

                float iou = calculateIou(tracks_[ti].box, detections[di].box);
                if (iou > bestIou) {
                    bestIou = iou;
                    bestDet = di;
                }
            }

            if (bestDet >= 0) {
                // 重新捕获成功: 将匹配加入结果
                matched_track[ti] = true;
                matched_det[bestDet] = true;
                matches.push_back({(int)ti, bestDet});
                s_reacquisitionCount++;
                if (s_reacquisitionCount % 10 == 0) {
                    qDebug() << "[T-TRACK] 二次匹配重新捕获 | track_id:" << tracks_[ti].id
                             << "class:" << tracks_[ti].class_id
                             << "IOU:" << bestIou << "(宽松阈值:" << relaxedIou << ")"
                             << "| 累计重新捕获:" << s_reacquisitionCount << "次";
                }
            }
        }
    }

    // 2. 更新匹配到的跟踪框
    for (const auto& m : matches) {
        int track_idx = m.first;
        int det_idx = m.second;

        matched_track[track_idx] = true;
        matched_det[det_idx] = true;

        // 更新跟踪框位置（平滑处理）
        auto& track = tracks_[track_idx];
        track.box = detections[det_idx].box;
        track.confidence = detections[det_idx].confidence;
        track.lost_frame = 0;
        track.hit_count++;

        // 连续命中达到阈值且未计数，则计数+1 + 分类别计数
        if (track.hit_count >= min_hit_frames_ && !track.counted) {
            track.counted = true;
            total_count_++;
            // [P0-Fault2-Fix] 分类别缺陷计数递增
            if (track.class_id >= 0 && track.class_id < 3) {
                class_counts_[track.class_id]++;
            }
            // [P0-Fault2-Fix] 记录缺陷计数更新
            static const char* kClassNames[3] = {"scratch", "chip", "stain"};
            qDebug() << "[缺陷计数] 新缺陷确认 | track_id:" << track.id
                     << "| class:" << track.class_id
                     << "(" << (track.class_id >= 0 && track.class_id < 3
                                ? kClassNames[track.class_id] : "?") << ")"
                     << "| conf:" << track.confidence
                     << "| 累计总数:" << total_count_
                     << "| scratch:" << class_counts_[0]
                     << "| chip:" << class_counts_[1]
                     << "| stain:" << class_counts_[2];
        }
    }

    // 3. 未匹配的跟踪框：丢失帧数+1
    for (size_t i = 0; i < tracks_.size(); i++) {
        if (!matched_track[i]) {
            tracks_[i].lost_frame++;
        }
    }

    // [Fault3-Fix] 分级删除策略：
    //   - 未确认的track(counted=false): 使用max_disappear_frames_(默认3帧), 快速清除单帧噪声
    //   - 已确认的track(counted=true):  使用max_lost_frames_(默认10帧), 允许短暂遮挡后恢复
    int noiseRemovedCount = 0;  // 噪声过滤计数（本次update清除的单帧噪声数）
    tracks_.erase(
        std::remove_if(tracks_.begin(), tracks_.end(), [this, &noiseRemovedCount](const TrackedTarget& t) {
            int threshold = t.counted ? max_lost_frames_ : max_disappear_frames_;
            bool shouldRemove = t.lost_frame > threshold;
            if (shouldRemove && !t.counted && t.hit_count < min_hit_frames_) {
                noiseRemovedCount++;  // 统计单帧噪声过滤
            }
            return shouldRemove;
        }),
        tracks_.end()
    );

    // [Fault3-Fix] 噪声过滤日志：每30帧汇总输出一次，辅助调优min_hit_frames/max_disappear_frames
    if (noiseRemovedCount > 0) {
        static int s_noiseTotalRemoved = 0;
        static int s_noiseLogFrame = 0;
        s_noiseTotalRemoved += noiseRemovedCount;
        s_noiseLogFrame++;
        if (s_noiseLogFrame % 30 == 0) {
            qDebug() << "[噪声过滤] 单帧噪声已清除:" << noiseRemovedCount
                     << "个(本帧) | 累计清除:" << s_noiseTotalRemoved
                     << "个 | 策略: 未确认track消失>" << max_disappear_frames_
                     << "帧即删除, 需连续≥" << min_hit_frames_
                     << "帧命中才确认";
        }
    }

    // 4. 未匹配的检测框：新建跟踪目标
    for (int i = 0; i < detections.size(); i++) {
        if (!matched_det[i]) {
            TrackedTarget new_track;
            new_track.id = next_id_++;
            new_track.box = detections[i].box;
            new_track.confidence = detections[i].confidence;
            new_track.class_id = detections[i].class_id;
            new_track.class_name = detections[i].className;
            new_track.lost_frame = 0;
            new_track.hit_count = 1;
            new_track.counted = false;
            new_track.level = detections[i].level;  /* 国赛冲刺：保留上游自适应阈值计算的等级 */
            tracks_.push_back(new_track);
        }
    }

    // 5. 生成输出结果（只输出已确认的跟踪目标）
    for (const auto& track : tracks_) {
        if (track.hit_count >= min_hit_frames_) {
            DetectionBox box;
            box.class_id = track.class_id;
            box.confidence = track.confidence;
            box.box = track.box;
            box.className = track.class_name;
            box.track_id = track.id;

            /* 国赛冲刺：DefectTracker只做跟踪不做等级判定。
             *   等级已由postprocess_thread.cpp使用自适应动态阈值(s_emaBias)计算完成，
             *   直接保留上游传入的level，不做任何硬编码宏覆写。 */
            box.level = track.level;

            result.append(box);
        }
    }

    // [T-TRACK] 跟踪器出口 — 每10帧打印输出汇总
    {
        static int s_trkExit = 0; s_trkExit++;
        if (s_trkExit % 10 == 0) {
            int confirmed=0, pending=0;
            for (auto& t : tracks_) {
                if (t.hit_count >= min_hit_frames_) confirmed++; else pending++;
            }
            qDebug() << "[T-TRACK] 跟踪器出口 | 输入:" << detections.size()
                     << "→ 输出(已确认):" << result.size() << "框"
                     << "| 活跃track:" << tracks_.size()
                     << "(已确认" << confirmed << " 待确认" << pending << ")"
                     << "| 累计缺陷:" << total_count_
                     << "| scratch:" << class_counts_[0]
                     << " chip:" << class_counts_[1]
                     << " stain:" << class_counts_[2];
        }
    }

    return result;
}