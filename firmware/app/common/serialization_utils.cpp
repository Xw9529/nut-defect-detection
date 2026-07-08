// =====================================================================
// serialization_utils.cpp — 结构体 ↔ QByteArray 序列化实现
// =====================================================================

#include "serialization_utils.h"
#include "data_structs.h"
#include <QDataStream>
#include <QIODevice>

// ==================== ROIConfig ====================

QByteArray roiConfigToBytes(const ROIConfig& roi) {
    QByteArray data;
    QDataStream stream(&data, QIODevice::WriteOnly);
    stream << roi.enable << roi.x << roi.y << roi.width << roi.height;
    return data;
}

ROIConfig bytesToRoiConfig(const QByteArray& data) {
    ROIConfig roi;
    QDataStream stream(data);
    stream >> roi.enable >> roi.x >> roi.y >> roi.width >> roi.height;
    return roi;
}

// ==================== DetectionBox 列表 ====================

QByteArray detectionBoxListToBytes(const QList<DetectionBox>& boxes) {
    QByteArray data;
    QDataStream stream(&data, QIODevice::WriteOnly);
    stream << (qint32)boxes.size();
    for (const auto& box : boxes) {
        stream << box.class_id << box.confidence
               << box.box.x() << box.box.y() << box.box.width() << box.box.height()
               << box.className << (qint32)box.level << box.track_id;
    }
    return data;
}

QList<DetectionBox> bytesToDetectionBoxList(const QByteArray& data) {
    QList<DetectionBox> boxes;
    QDataStream stream(data);
    qint32 count = 0;
    stream >> count;
    for (qint32 i = 0; i < count; ++i) {
        DetectionBox box;
        qint32 level = 0;
        int x = 0, y = 0, w = 0, h = 0;
        stream >> box.class_id >> box.confidence >> x >> y >> w >> h
               >> box.className >> level >> box.track_id;
        box.box = QRect(x, y, w, h);
        box.level = static_cast<DefectLevel>(level);
        boxes.append(box);
    }
    return boxes;
}

// ==================== DefectRecord ====================

QByteArray defectRecordToBytes(const DefectRecord& record) {
    QByteArray data;
    QDataStream stream(&data, QIODevice::WriteOnly);
    stream << record.timestamp << record.className << record.confidence
           << record.x << record.y << record.w << record.h
           << record.imagePath << (qint32)record.level << record.track_id;
    return data;
}

DefectRecord bytesToDefectRecord(const QByteArray& data) {
    DefectRecord record;
    QDataStream stream(data);
    qint32 level = 0;
    stream >> record.timestamp >> record.className >> record.confidence
           >> record.x >> record.y >> record.w >> record.h
           >> record.imagePath >> level >> record.track_id;
    record.level = static_cast<DefectLevel>(level);
    return record;
}

// ==================== PerformanceStats ====================

QByteArray perfStatsToBytes(const PerformanceStats& stats) {
    QByteArray data;
    QDataStream stream(&data, QIODevice::WriteOnly);
    stream << stats.capture_fps << stats.infer_fps
           << stats.preprocess_ms << stats.infer_ms << stats.postprocess_ms
           << stats.total_latency_ms << stats.cpu_temp << stats.npu_temp
           << stats.success_rate << stats.defect_count_today << stats.alarm_count
           << (qint32)stats.current_mode;
    /* 国赛冲刺：序列化新增的9个字段 — 自适应阈值+统计+运行数据 */
    stream << stats.normal_count << stats.light_count
           << stats.cpu_usage << stats.npu_usage
           << stats.adaptive_threshold << stats.total_processed
           << stats.runtime_seconds << stats.base_threshold
           << stats.applied_bias;
    return data;
}

PerformanceStats bytesToPerfStats(const QByteArray& data) {
    PerformanceStats stats;
    QDataStream stream(data);
    qint32 mode = 0;
    stream >> stats.capture_fps >> stats.infer_fps
           >> stats.preprocess_ms >> stats.infer_ms >> stats.postprocess_ms
           >> stats.total_latency_ms >> stats.cpu_temp >> stats.npu_temp
           >> stats.success_rate >> stats.defect_count_today >> stats.alarm_count
           >> mode;
    stats.current_mode = static_cast<ScheduleMode>(mode);
    /* 国赛冲刺：反序列化新增的9个字段 */
    if (!stream.atEnd()) {
        stream >> stats.normal_count >> stats.light_count
               >> stats.cpu_usage >> stats.npu_usage
               >> stats.adaptive_threshold >> stats.total_processed
               >> stats.runtime_seconds >> stats.base_threshold
               >> stats.applied_bias;
    }
    return stats;
}

// ==================== FramePackage ====================

QByteArray framePackageToBytes(const FramePackage& pkg) {
    QByteArray data;
    QDataStream stream(&data, QIODevice::WriteOnly);
    // 只序列化轻量字段（QImage 通过隐式共享传递，不放入字节流）
    stream << pkg.timestamp << pkg.frame_id << pkg.buf_index
           << pkg.is_valid << pkg.preprocess_size
           << pkg.raw_tensor_count << pkg.cam_w << pkg.cam_h
           << pkg.letterbox_scale << pkg.letterbox_pad_x << pkg.letterbox_pad_y
           << pkg.raw_valid;
    return data;
}

FramePackage bytesToFramePackage(const QByteArray& data) {
    FramePackage pkg;
    QDataStream stream(data);
    stream >> pkg.timestamp >> pkg.frame_id >> pkg.buf_index
           >> pkg.is_valid >> pkg.preprocess_size
           >> pkg.raw_tensor_count >> pkg.cam_w >> pkg.cam_h
           >> pkg.letterbox_scale >> pkg.letterbox_pad_x >> pkg.letterbox_pad_y
           >> pkg.raw_valid;
    return pkg;
}
