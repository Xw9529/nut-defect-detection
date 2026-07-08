#ifndef THREAD_WDT_H
#define THREAD_WDT_H

// 【修复P1-3】补充线程看门狗完整运行机制：启动/停止/注册/反注册接口

#include <pthread.h>
#include <string>
#include <chrono>
#include <atomic>

// 线程级看门狗：每个业务线程独立超时检测
struct ThreadWatchdog {
    std::chrono::steady_clock::time_point last_feed_time;
    int  timeout_ms  = 3000;
    bool counted     = false;  // 是否已计入超时告警（防止重复日志刷屏）
    std::string name;          // 线程名称（日志标识用）

    void Feed();
    static void Register(const std::string& name, int timeoutMs);
    static void Unregister();
    static bool StartMonitor();   // 启动监控线程
    static void StopMonitor();    // 停止监控线程（阻塞等待）
};

// 看门狗监控线程入口（内部使用）
void* WatchdogMonitor(void* arg);

#endif // THREAD_WDT_H
