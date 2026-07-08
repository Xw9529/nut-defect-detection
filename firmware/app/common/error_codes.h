#ifndef ERROR_CODES_H
#define ERROR_CODES_H

#include <QString>

// 错误码规则：[模块 2位] + [错误类型 2位] + [具体错误 2位]
// 例如：10 01 01 -> 相机模块 - 连接错误 - 找不到设备

enum class ErrorCode : int {
    // --- 成功 ---
    SUCCESS = 0,

    // --- 10: 相机与视觉模块 ---
    CAM_NOT_FOUND       = 100101,
    CAM_DISCONNECTED    = 100102,
    CAM_TRIGGER_TIMEOUT = 100201,
    VISION_RGA_FAILED   = 100301,

    // --- 20: AI 推理引擎 (NPU) ---
    NPU_MODEL_LOAD_FAIL = 200101,
    NPU_INFER_TIMEOUT   = 200201,
    NPU_POSTPROC_CRASH  = 200301,

    // --- 30: 硬件 IO 与 PLC ---
    PLC_CONNECT_FAIL    = 300101,
    PLC_COMM_TIMEOUT    = 300102,
    LIGHT_CTRL_FAIL     = 300201,

    // --- 90: 系统与硬件状态 ---
    SYS_CONFIG_CORRUPT  = 900101,
    SYS_TEMP_CRITICAL   = 900201,
    SYS_DISK_FULL       = 900301
};

// 【优化P2-9】补全全部14个错误码的中文描述，覆盖原因与常见触发场景
inline QString getErrorDescription(ErrorCode code) {
    switch (code) {
        case ErrorCode::SUCCESS:              return "正常";
        case ErrorCode::CAM_NOT_FOUND:        return "未检测到工业相机 — 请检查 USB/网线连接";
        case ErrorCode::CAM_DISCONNECTED:     return "相机连接断开 — 正在尝试自动重连...";
        case ErrorCode::CAM_TRIGGER_TIMEOUT:  return "相机触发超时 — 检查曝光时间/触发信号";
        case ErrorCode::VISION_RGA_FAILED:    return "RGA 2D加速器操作失败 — 自动降级为CPU处理";
        case ErrorCode::NPU_MODEL_LOAD_FAIL:  return "AI模型加载失败 — 请检查 .rknn 模型文件与NPU驱动";
        case ErrorCode::NPU_INFER_TIMEOUT:    return "NPU推理超时 — 模型可能过大或NPU时钟异常";
        case ErrorCode::NPU_POSTPROC_CRASH:   return "后处理异常 — 推理输出张量格式不匹配";
        case ErrorCode::PLC_CONNECT_FAIL:     return "串口设备连接失败 — 检查 /dev/ttyS4 与接线";
        case ErrorCode::PLC_COMM_TIMEOUT:     return "串口通信超时 — 检查波特率/GND/接线质量";
        case ErrorCode::LIGHT_CTRL_FAIL:      return "光源控制失败 — 检查光源电源与连接";
        case ErrorCode::SYS_CONFIG_CORRUPT:   return "配置文件损坏 — 已启默认参数容错运行";
        case ErrorCode::SYS_TEMP_CRITICAL:    return "设备温度过高(>85°C) — 已触发降频保护, 请改善散热";
        case ErrorCode::SYS_DISK_FULL:        return "磁盘空间不足(<100MB) — 已触发自动清理, 请扩容";
        default: return QString("未知错误 (Code: %1)").arg(static_cast<int>(code));
    }
}

#endif // ERROR_CODES_H