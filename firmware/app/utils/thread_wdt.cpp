// 【修复P1-3】补充线程看门狗完整运行机制
//   - StartMonitor(): 创建独立 pthread 监控线程，每 100ms 检查各线程喂狗状态
//   - StopMonitor():  设置退出标志，join 等待监控线程退出
//   - Register():     业务线程注册看门狗（name 用于日志标识）
//   - Unregister():   业务线程退出前解除注册，防止残留误报
//   - 为 Camera/Preprocess/Detection/Postprocess 四线程提供便捷注册宏

#include "thread_wdt.h"
#include <QtGlobal>
#include <unistd.h>
#include <cstdio>
#include <map>
#include <mutex>

static std::map<pthread_t, ThreadWatchdog> g_watchdogs;
static std::mutex  g_wdt_mutex;
static pthread_t   g_monitor_thread = 0;
static std::atomic<bool> g_monitor_running{false};

void ThreadWatchdog::Feed() {
    last_feed_time = std::chrono::steady_clock::now();
}

void ThreadWatchdog::Register(const std::string& name, int timeoutMs) {
    pthread_t tid = pthread_self();
    ThreadWatchdog wdt;
    wdt.name       = name;
    wdt.timeout_ms = timeoutMs;
    wdt.counted    = false;
    wdt.Feed();

    std::lock_guard<std::mutex> lock(g_wdt_mutex);
    g_watchdogs[tid] = wdt;
}

void ThreadWatchdog::Unregister() {
    pthread_t tid = pthread_self();
    std::lock_guard<std::mutex> lock(g_wdt_mutex);
    g_watchdogs.erase(tid);
}

bool ThreadWatchdog::StartMonitor() {
    if (g_monitor_running.load()) return true;  // 已经启动
    g_monitor_running.store(true);
    int ret = pthread_create(&g_monitor_thread, nullptr, WatchdogMonitor, nullptr);
    if (ret != 0) {
        g_monitor_running.store(false);
        fprintf(stderr, "[Watchdog] 创建监控线程失败, ret=%d\n", ret);
        return false;
    }
    return true;
}

void ThreadWatchdog::StopMonitor() {
    g_monitor_running.store(false);
    if (g_monitor_thread != 0) {
        pthread_join(g_monitor_thread, nullptr);
        g_monitor_thread = 0;
    }
}

void* WatchdogMonitor(void* arg) {
    Q_UNUSED(arg);
    while (g_monitor_running.load()) {
        {
            std::lock_guard<std::mutex> lock(g_wdt_mutex);
            for (auto& pair : g_watchdogs) {
                auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - pair.second.last_feed_time).count();

                if (elapsed > pair.second.timeout_ms) {
                    if (!pair.second.counted) {
                        fprintf(stderr, "[Watchdog] 线程 \"%s\" (tid=%lu) 超时! "
                                "elapsed=%lldms > timeout=%dms\n",
                                pair.second.name.c_str(),
                                (unsigned long)pair.first,
                                (long long)elapsed,
                                pair.second.timeout_ms);
                        pair.second.counted = true;  // 防止重复刷日志
                    }
                    // 重置看门狗，若持续超时则每轮都会触发（但日志只打一次）
                    pair.second.Feed();
                } else {
                    pair.second.counted = false;  // 恢复正常，重置标志
                }
            }
        }
        usleep(100000); // 100ms 检查周期
    }
    return nullptr;
}
