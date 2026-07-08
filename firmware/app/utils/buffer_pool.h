#ifndef BUFFER_POOL_H
#define BUFFER_POOL_H

#include <queue>
#include <mutex>
#include <memory>
#include <opencv2/core.hpp>

// Mat 内存池实现，x86 模拟模式使用
/**
 * @brief 线程安全的 cv::Mat 内存池
 * 避免在推理和渲染线程中频繁分配和释放图像内存。
 */
class MatPool {
public:
    static MatPool& instance() {
        static MatPool inst;
        return inst;
    }

    // 获取一个指定大小的 Mat (如果池子里有，直接复用；没有则新建)
    cv::Mat acquire(int rows, int cols, int type) {
        std::lock_guard<std::mutex> lock(m_mutex);
        
        // 简单策略：寻找尺寸和类型匹配的 Mat
        for (auto it = m_pool.begin(); it != m_pool.end(); ++it) {
            if (it->rows == rows && it->cols == cols && it->type() == type) {
                cv::Mat mat = *it;
                m_pool.erase(it);
                return mat;
            }
        }
        
        // 池中没有合适的，创建新的
        return cv::Mat(rows, cols, type);
    }

    // 归还 Mat 到池中
    void release(cv::Mat mat) {
        std::lock_guard<std::mutex> lock(m_mutex);
        // 限制池的最大容量，防止内存无限膨胀
        if (m_pool.size() < MAX_POOL_SIZE) {
            m_pool.push_back(mat);
        }
    }

private:
    MatPool() {}
    ~MatPool() {}
    
    std::vector<cv::Mat> m_pool;
    std::mutex m_mutex;
    const size_t MAX_POOL_SIZE = 10; // 最多缓存 10 帧
};

// [Fix S-12] RAII栈守卫: 构造时acquire、析构时release，避免手动管理MatPool遗漏释放
class MatBufferGuard {
public:
    MatBufferGuard(int rows, int cols, int type)
        : m_mat(MatPool::instance().acquire(rows, cols, type)) {}
    ~MatBufferGuard() { MatPool::instance().release(m_mat); }

    MatBufferGuard(const MatBufferGuard&) = delete;
    MatBufferGuard& operator=(const MatBufferGuard&) = delete;

    cv::Mat& get()       { return m_mat; }
    operator cv::Mat&()  { return m_mat; }

private:
    cv::Mat m_mat;
};

#endif // BUFFER_POOL_H