#ifndef SHARED_BUFFER_H
#define SHARED_BUFFER_H

#include <QMutex>
#include <QWaitCondition>
#include <queue>
#include <atomic>    // [Fix S-8] std::atomic 保证m_max_size多线程读写可见性

template <typename T>
class SharedBuffer {
public:
    // [Fix M-12] 取帧状态枚举：区分超时、正常取帧、清空唤醒，便于上层调试日志
    enum class PopStatus {
        Ok,           // 成功获取帧
        Timeout,      // 等待超时（正常空闲）
        WokenEmpty,   // 被clear()/wakeAll()唤醒但队列为空（停止信号）
    };

    explicit SharedBuffer(size_t max_size = 3) : m_max_size(max_size) {}

    // 推入新帧：队列满则丢弃最旧帧，保证永远处理最新数据
    void pushOverwrite(const T& item) {
        QMutexLocker locker(&m_mutex);
        if (m_buffer.size() >= m_max_size.load(std::memory_order_acquire)) {  // [Fix S-8]
            m_buffer.pop();
        }
        m_buffer.push(item);
        m_cond.wakeOne();
    }

    // [Fix M-6] 右值引用重载：移动语义避免 FramePackage 深拷贝 preprocess_data
    //   调用方使用 std::move(frameData) 即可避免 ~1.2MB 的 malloc+memcpy 开销
    void pushOverwrite(T&& item) {
        QMutexLocker locker(&m_mutex);
        if (m_buffer.size() >= m_max_size.load(std::memory_order_acquire)) {  // [Fix S-8]
            m_buffer.pop();
        }
        m_buffer.push(std::move(item));
        m_cond.wakeOne();
    }

    // 阻塞式获取，无数据则等待
    T pop() {
        QMutexLocker locker(&m_mutex);
        while (m_buffer.empty()) {
            m_cond.wait(&m_mutex);
        }
        T item = std::move(m_buffer.front());  // Audit Fix: [M-5] move语义避免preprocess_data(~1.2MB)深拷贝
        m_buffer.pop();
        return item;
    }

    // 非阻塞尝试获取，用于UI刷新等不允许阻塞的场景
    bool tryPop(T& item) {
        QMutexLocker locker(&m_mutex);
        if (m_buffer.empty()) {
            return false;
        }
        item = std::move(m_buffer.front());  // Audit Fix: [M-5] move语义避免深拷贝
        m_buffer.pop();
        return true;
    }

    // 带超时的阻塞获取，单位毫秒（保持原有bool接口兼容）
    bool tryPopWithTimeout(T& item, int timeout_ms) {
        PopStatus st = tryPopWithTimeoutEx(item, timeout_ms);
        return st == PopStatus::Ok;
    }

    // [Fix M-12] 增强版：返回PopStatus枚举区分超时/唤醒/成功，便于调试与性能分析
    PopStatus tryPopWithTimeoutEx(T& item, int timeout_ms) {
        QMutexLocker locker(&m_mutex);
        if (m_buffer.empty()) {
            if (!m_cond.wait(&m_mutex, timeout_ms)) {
                return PopStatus::Timeout;
            }
        }
        if (m_buffer.empty()) return PopStatus::WokenEmpty;
        item = std::move(m_buffer.front());  // Audit Fix: [M-5] move语义避免深拷贝
        m_buffer.pop();
        return PopStatus::Ok;
    }

    // 清空缓冲区
    void clear() {
        QMutexLocker locker(&m_mutex);
        std::queue<T> empty;
        std::swap(m_buffer, empty);
        m_cond.wakeAll(); // 唤醒所有等待线程，保证退出及时
    }

    // 获取当前队列大小
    size_t size() const {
        QMutexLocker locker(&m_mutex);
        return m_buffer.size();
    }

    // 设置最大队列长度
    // [Fix S-8] m_max_size 改为 std::atomic，保证无锁读写的线程间可见性
    void setMaxSize(size_t max_size) {
        m_max_size.store(max_size, std::memory_order_release);
    }

private:
    mutable QMutex m_mutex;
    QWaitCondition m_cond;
    std::queue<T> m_buffer;
    std::atomic<size_t> m_max_size;  // [Fix S-8]
};

#endif // SHARED_BUFFER_H