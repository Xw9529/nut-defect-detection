#ifndef THERMAL_MONITOR_H
#define THERMAL_MONITOR_H

#include <QObject>
#include <QTimer>
#include <atomic>        // [CRITICAL-6] std::atomic跨线程安全读写
#include "common/enum_types.h"

class ThermalMonitor : public QObject {
    Q_OBJECT
public:
    explicit ThermalMonitor(QObject *parent = nullptr);
    ~ThermalMonitor() override;

    /* 修复N-P0-1：单例模式，供跨模块(如PostprocessThread自适应光照)直接访问。
     *   懒汉式初始化，首次调用时创建parentless实例，进程生命周期内唯一。 */
    static ThermalMonitor& instance();

    // 启动监控
    void start(int intervalMs = 3000);
    // 停止监控
    void stop();

    // 获取当前温度 — [CRITICAL-6 Fix] memory_order_acquire保证ARM64读可见性
    float getCpuTemp() const { return cpu_temp_.load(std::memory_order_acquire); }
    float getNpuTemp() const { return npu_temp_.load(std::memory_order_acquire); }

    // 设置阈值 — 启动时一次性设置，无并发风险，保留普通类型
    void setWarningThreshold(float temp) { warning_temp_ = temp; }
    void setCriticalThreshold(float temp) { critical_temp_ = temp; }

    // 获取当前调度模式 — [CRITICAL-6 Fix] atomic读取
    ScheduleMode getCurrentMode() const {
        return static_cast<ScheduleMode>(
            current_mode_.load(std::memory_order_acquire));
    }

    /**
     * @brief 自适应光照：根据BH1750 lux值动态计算置信度阈值偏置
     * @param lux BH1750传感器读取的环境光照值(lux)，<0表示传感器离线
     * @return 偏置值(float)，叠加到各类别置信度阈值上
     *         暗光(<50lux) → 负偏置(-0.10)更宽容防漏检
     *         正常(50~200lux) → 0 使用默认值
     *         强光(>200lux) → 正偏置(+0.05)更严格抑制误检
     * @note  配置键 Light/LowLuxThreshold, Light/HighLuxThreshold,
     *        Light/DarkConfBias, Light/BrightConfBias 可在system_config.ini中调整
     */
    float getLightThresholdBias(float lux) const;

    /**
     * @brief 工件感知调度：工件到位→PERFORMANCE, 无工件→POWERSAVE
     * @param active true=工件到位(切PERFORMANCE), false=无工件(切POWERSAVE)
     * @note  温度保护: 若CPU/NPU温度≥critical_temp_则拒绝切换到PERFORMANCE
     *        同时调用setCpuFrequency()调节CPU governor
     */
    void setWorkpieceActive(bool active);
    // [CRITICAL-6 Fix] atomic读: 保证跨线程可见性
    bool isWorkpieceActive() const { return workpiece_active_.load(std::memory_order_acquire); }

    /**
     * @brief CPU频率缩放：写入sysfs调节A55/A76两个cluster的scaling_governor
     * @param governor Linux cpufreq governor名称 ("performance"/"ondemand"/"powersave")
     * @return true=写入成功, false=失败(x86平台恒返回false)
     * @note  仅RK3588 ARM64平台有效，x86/Mock模式为空实现
     */
    bool setCpuFrequency(const QString& governor);

signals:
    void temperatureUpdated(float cpuTemp, float npuTemp);
    void scheduleModeChanged(ScheduleMode mode);
    void systemWarning(int code, const QString& msg);

private slots:
    void checkTemperature();

private:
    float readSysfsTemp(const QString& path);
    void updateScheduleMode();

    QTimer* timer_;

    // [CRITICAL-6 Fix] 跨线程共享变量改用std::atomic, 消除ARM64弱内存序数据竞争(UB)
    //   - 写入端: memory_order_release (checkTemperature / setWorkpieceActive)
    //   - 读取端: memory_order_acquire (getCpuTemp / getNpuTemp / getCurrentMode / isWorkpieceActive)
    //   - float在ARM64上32bit对齐, atomic操作无锁(通过LDXR/STXR指令)
    std::atomic<float> cpu_temp_{0.0f};
    std::atomic<float> npu_temp_{0.0f};

    // 温度阈值 — 启动时一次性设置后只读, 无并发风险, 保留普通类型
    float warning_temp_ = 75.0f;
    float critical_temp_ = 85.0f;

    // 调度模式 — [CRITICAL-6 Fix] atomic: checkTemperature/setWorkpieceActive跨线程读写
    std::atomic<int> current_mode_{static_cast<int>(ScheduleMode::PERFORMANCE)};
    std::atomic<int> mode_hold_count_{0};    // 模式保持计数，防抖

    // RK3588温度节点路径
    QString cpu_temp_path_ = "/sys/class/thermal/thermal_zone0/temp";
    QString npu_temp_path_ = "/sys/class/thermal/thermal_zone2/temp";

    // [CRITICAL-6 Fix] 工件到位标志: setWorkpieceActive(工作线程)→isWorkpieceActive(主线程)
    std::atomic<bool> workpiece_active_{true};  // 默认true=常开(自由运行模式)
    QString cpu_gov_path_ = "/sys/devices/system/cpu/cpufreq/policy0/scaling_governor";
};

#endif // THERMAL_MONITOR_H
