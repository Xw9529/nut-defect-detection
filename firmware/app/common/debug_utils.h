#ifndef DEBUG_UTILS_H
#define DEBUG_UTILS_H
/**
 * @file    debug_utils.h
 * @brief   [白盒验证] 全链路统一格式调试日志工具
 *
 * 用法:
 *   1. 在需要调试日志的文件中 #include "common/debug_utils.h"
 *   2. 使用 DBG_LOG(frameId, "Module", "event description %d", val);
 *   3. 受 system_config.ini [Debug] debug_log_enabled 开关统一控制
 *   4. 格式: [Frame N] Module: event description
 *
 * 设计约束:
 *   - 默认关闭(debug_log_enabled=false)，不影响正常运行性能
 *   - 每30帧刷新一次配置，避免每帧读取INI文件
 *   - 不修改任何业务逻辑
 */

#include <QDebug>
#include <atomic>
#include "utils/config_manager.h"

/** @brief 检查调试日志是否启用（每30帧刷新配置缓存） */
/* 修复P1-12：将静态缓存变量改为std::atomic原子类型，消除ARM多线程数据竞争。
 *   旧实现使用普通int，多线程同时写入时可能导致部分写入值被读到→日志行为不可预测。 */
inline bool debugLogEnabled(int frameId) {
    static std::atomic<int> s_cachedEnabled{-1};  // -1=未初始化
    static std::atomic<int> s_lastCheckFrame{-999};
    int lastCheck = s_lastCheckFrame.load(std::memory_order_relaxed);
    if (frameId - lastCheck >= 30 || s_cachedEnabled.load(std::memory_order_relaxed) < 0) {
        s_lastCheckFrame.store(frameId, std::memory_order_relaxed);
        int enabled = ConfigManager::instance()
            .getValue("Debug/debug_log_enabled", false).toBool() ? 1 : 0;
        s_cachedEnabled.store(enabled, std::memory_order_relaxed);
    }
    return s_cachedEnabled.load(std::memory_order_relaxed) == 1;
}

/** @brief [白盒验证] 统一格式调试日志宏
 *  @param frameId  帧号
 *  @param module   模块名 (如 "Camera", "Preprocess", "Infer", "Postprocess", "StateMachine")
 *  @param fmt      格式化字符串 (printf风格)
 *  @param ...      可变参数 (修复P1-13：支持0个额外参数，使用##__VA_ARGS__避免编译错误)
 */
/* 修复P1-13：使用##__VA_ARGS__ GCC/Clang扩展，当__VA_ARGS__为空时自动移除前导逗号。
 *   旧实现DBG_LOG(frameId,"TAG","no args")会展开为QString("no args").arg()→编译失败。
 *   配合DBG_LOG0作为无参数场景的备选(当编译器不支持##__VA_ARGS__时使用)。 */
#define DBG_LOG(frameId, module, fmt, ...) \
    do { \
        if (debugLogEnabled(frameId)) { \
            qDebug() << "[Frame" << frameId << "]" << module << ":" \
                     << QString::asprintf(fmt, ##__VA_ARGS__); \
        } \
    } while(0)

/** @brief 简化版: 无额外格式化参数 */
#define DBG_LOG0(frameId, module, msg) \
    do { \
        if (debugLogEnabled(frameId)) { \
            qDebug() << "[Frame" << frameId << "]" << module << ":" << msg; \
        } \
    } while(0)

// =====================================================================
// [L-2 Fix] 引擎层统一日志宏 — 替代分散的 printf/fprintf，统一对接Qt日志系统
//
// 使用方式：
//   ENGINE_LOG(  "RknnEngine", "模型加载完成, 输入:%dx%d", w, h);
//   ENGINE_WARN( "RgaUtils",   "RGA不可用, 降级CPU");
//   ENGINE_ERROR("YOLOv8",     "rknn_init失败, 错误码:%d", ret);
//
// ERROR级别同时输出到stderr，确保控制台可见（现场排障关键路径）
// =====================================================================
#define ENGINE_LOG(module, fmt, ...) \
    do { qInfo()    << "[" << module << "]" << QString::asprintf(fmt, ##__VA_ARGS__); } while(0)

#define ENGINE_WARN(module, fmt, ...) \
    do { qWarning() << "[" << module << "]" << QString::asprintf(fmt, ##__VA_ARGS__); } while(0)

#define ENGINE_ERROR(module, fmt, ...) \
    do { \
        qCritical() << "[" << module << "]" << QString::asprintf(fmt, ##__VA_ARGS__); \
        fprintf(stderr, "[ERROR][%s] ", module); \
        fprintf(stderr, fmt "\n", ##__VA_ARGS__); \
    } while(0)

#endif // DEBUG_UTILS_H
