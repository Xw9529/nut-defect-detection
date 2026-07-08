#ifndef SERIALIZATION_UTILS_H
#define SERIALIZATION_UTILS_H

// =====================================================================
// serialization_utils.h — 结构体 ↔ QByteArray 序列化工具（Layer 2 纯业务层）
//
// 所有自定义结构体通过 QDataStream 序列化为字节流，供 Layer 1 (Q_OBJECT)
// 信号槽跨层传递。序列化/反序列化函数仅供 .cpp 实现文件调用。
// =====================================================================

#include <QByteArray>
#include <QList>

// 前置声明（完整定义见 data_structs.h）
struct ROIConfig;
struct DetectResult;
struct DetectionBox;
struct FramePackage;
struct DefectRecord;
struct PerformanceStats;

// ==================== 序列化函数声明 ====================

// ROIConfig
QByteArray roiConfigToBytes(const ROIConfig& roi);
ROIConfig   bytesToRoiConfig(const QByteArray& data);

// DetectionBox 列表（信号常用类型）
QByteArray           detectionBoxListToBytes(const QList<DetectionBox>& boxes);
QList<DetectionBox>  bytesToDetectionBoxList(const QByteArray& data);

// DefectRecord
QByteArray   defectRecordToBytes(const DefectRecord& record);
DefectRecord bytesToDefectRecord(const QByteArray& data);

// PerformanceStats
QByteArray       perfStatsToBytes(const PerformanceStats& stats);
PerformanceStats bytesToPerfStats(const QByteArray& data);

// FramePackage（线程间传递用）
QByteArray   framePackageToBytes(const FramePackage& pkg);
FramePackage bytesToFramePackage(const QByteArray& data);

#endif // SERIALIZATION_UTILS_H
