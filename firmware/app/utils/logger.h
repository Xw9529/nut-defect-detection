#ifndef LOGGER_H
#define LOGGER_H

#include <QString>

namespace Logger {
    // 初始化日志系统 (在 main.cpp 中调用)
    void init(const QString &logDir = "logs");
    
    // 自定义日志输出宏 (可选)
    void logInfo(const QString &msg);
    void logError(const QString &msg);
}

#endif // LOGGER_H