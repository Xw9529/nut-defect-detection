#ifndef ENUM_TYPES_H
#define ENUM_TYPES_H

// =====================================================================
// enum_types.h — 纯枚举定义头文件（零STL依赖，零结构体依赖）
//
// 用途：Q_OBJECT 元对象头可安全引入，moc 解析无任何模板/STL报错风险。
//       所有自定义 enum class 集中管理，不依赖任何业务头文件。
// =====================================================================

#include <QMetaType>

// 系统调度模式（温度自适应）
enum class ScheduleMode {
    PERFORMANCE = 0,    // 性能模式：三核满速，不跳帧
    BALANCED    = 1,    // 平衡模式：双核，2帧推理1次
    POWERSAVE   = 2     // 省电模式：单核，3帧推理1次
};

// 缺陷等级
enum class DefectLevel {
    LIGHT   = 0,    // 轻微
    NORMAL  = 1,    // 一般
    SERIOUS = 2     // 严重
};

// 跨线程信号槽传递所需的 Qt 元类型注册
Q_DECLARE_METATYPE(ScheduleMode)
Q_DECLARE_METATYPE(DefectLevel)

#endif // ENUM_TYPES_H
