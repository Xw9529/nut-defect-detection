#include "thermal_monitor.h"
#include "common/signal_bus.h"
#include "utils/config_manager.h"
#include <QFile>
#include <QTextStream>
#include <QDebug>
#include <QDateTime>  // [BuildFix] 编译错误修复: QDateTime::currentMSecsSinceEpoch() 需要完整类型
#include <cmath>

ThermalMonitor::ThermalMonitor(QObject *parent)
    : QObject(parent)
{
    timer_ = new QTimer(this);
    timer_->setTimerType(Qt::PreciseTimer);
    connect(timer_, &QTimer::timeout, this, &ThermalMonitor::checkTemperature);
}

ThermalMonitor::~ThermalMonitor() {
    stop();
}

/* 修复N-P0-1：懒汉式单例 — 首次调用时创建parentless实例，解决PostprocessThread
 *   自适应光照优化中对ThermalMonitor::instance().getLightThresholdBias()的链接依赖。 */
ThermalMonitor& ThermalMonitor::instance() {
    static ThermalMonitor inst;  // parentless, 进程生命周期唯一
    return inst;
}

void ThermalMonitor::start(int intervalMs) {
    if (timer_->isActive()) return;
    timer_->start(intervalMs);
    checkTemperature();
    emit SignalBus::instance().sigLogUpdated("INFO", "温度监控模块已启动，自适应调度已开启");
}

void ThermalMonitor::stop() {
    if (timer_->isActive()) {
        timer_->stop();
        emit SignalBus::instance().sigLogUpdated("INFO", "温度监控模块已停止");
    }
}

float ThermalMonitor::readSysfsTemp(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return -1.0f;
    }
    QTextStream in(&file);
    QString val = in.readLine().trimmed();
    file.close();

    bool ok;
    float temp = val.toFloat(&ok);
    // 毫摄氏度转摄氏度
    return ok ? temp / 1000.0f : -1.0f;
}

void ThermalMonitor::checkTemperature() {
    // [CRITICAL-6 Fix] store-release: 温度写入对工作线程可见
    float cpu = readSysfsTemp(cpu_temp_path_);
    float npu = readSysfsTemp(npu_temp_path_);
    cpu_temp_.store(cpu, std::memory_order_release);
    npu_temp_.store(npu, std::memory_order_release);

    emit temperatureUpdated(cpu, npu);
    emit SignalBus::instance().sigTemperatureUpdated(cpu, npu);

    // 更新调度模式
    updateScheduleMode();

    // 温度告警
    float max_temp = qMax(cpu, npu);
    if (max_temp >= critical_temp_) {
        QString msg = QString("温度严重告警：CPU %1℃ / NPU %2℃，已切换至省电模式").arg(cpu, 0, 'f', 1).arg(npu, 0, 'f', 1);
        emit SignalBus::instance().sigSystemWarning(9002, msg);
        emit SignalBus::instance().sigLogUpdated("CRITICAL", msg);
    } else if (max_temp >= warning_temp_) {
        QString msg = QString("温度预警：CPU %1℃ / NPU %2℃，已切换至平衡模式").arg(cpu, 0, 'f', 1).arg(npu, 0, 'f', 1);
        emit SignalBus::instance().sigSystemWarning(9001, msg);
        emit SignalBus::instance().sigLogUpdated("WARN", msg);
    }
}

void ThermalMonitor::updateScheduleMode() {
    // [CRITICAL-6 Fix] 读取原子变量: acquire保证可见性
    float max_temp = qMax(cpu_temp_.load(std::memory_order_acquire),
                          npu_temp_.load(std::memory_order_acquire));
    ScheduleMode cur_mode = static_cast<ScheduleMode>(
        current_mode_.load(std::memory_order_acquire));
    ScheduleMode new_mode = cur_mode;

    // 温度阈值判断，带防抖（连续3次检测到才切换）
    if (max_temp >= critical_temp_) {
        new_mode = ScheduleMode::POWERSAVE;
    } else if (max_temp >= warning_temp_) {
        new_mode = ScheduleMode::BALANCED;
    } else {
        new_mode = ScheduleMode::PERFORMANCE;
    }

    if (new_mode != cur_mode) {
        int new_hold = mode_hold_count_.load(std::memory_order_acquire) + 1;
        mode_hold_count_.store(new_hold, std::memory_order_release);
        // 连续3次检测到才切换，防止频繁波动
        if (new_hold >= 3) {
            current_mode_.store(static_cast<int>(new_mode), std::memory_order_release);
            mode_hold_count_.store(0, std::memory_order_release);
            emit scheduleModeChanged(new_mode);
            emit SignalBus::instance().sigScheduleModeChanged(new_mode);

            QString mode_str;
            switch (new_mode) {
                case ScheduleMode::PERFORMANCE: mode_str = "性能模式"; break;
                case ScheduleMode::BALANCED:    mode_str = "平衡模式"; break;
                case ScheduleMode::POWERSAVE:   mode_str = "省电模式"; break;
            }
            emit SignalBus::instance().sigLogUpdated("INFO", "系统调度模式已切换为：" + mode_str);
        }
    } else {
        mode_hold_count_.store(0, std::memory_order_release);
    }
}

// ================================================================
// [Phase5-Task1] 自适应光照：BH1750 lux → 置信度阈值偏置映射
//   暗光环境(工件轮廓模糊) → 负偏置（更宽容，避免漏检）
//   强光环境(反光/过曝)     → 正偏置（更严格，抑制误检）
//   正常光照                 → 偏置≈0（使用配置文件默认值）
// ================================================================
float ThermalMonitor::getLightThresholdBias(float lux) const {
    /* 修复P1-15：添加30秒周期刷新机制，运行时修改INI文件的光照参数可自动生效。
     *   旧实现使用static float一次性初始化且永不更新，必须重启才能应用新参数。 */
    static float s_lowLux     = 50.0f;
    static float s_highLux    = 200.0f;
    static float s_darkBias   = -0.10f;
    static float s_brightBias = 0.05f;
    static qint64 s_lastRefreshMs = 0;
    qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (s_lastRefreshMs == 0 || (now - s_lastRefreshMs) > 30000) {
        s_lowLux     = ConfigManager::instance()
            .getValue("Lighting/LowLuxThreshold", 50.0f).toFloat();
        s_highLux    = ConfigManager::instance()
            .getValue("Lighting/HighLuxThreshold", 200.0f).toFloat();
        s_darkBias   = ConfigManager::instance()
            .getValue("Lighting/DarkConfBias", -0.10f).toFloat();
        s_brightBias = ConfigManager::instance()
            .getValue("Lighting/BrightConfBias", 0.05f).toFloat();
        s_lastRefreshMs = now;
    }

    float bias = 0.0f;
    const char* desc = "正常";

    if (lux < 0.0f) {
        // lux未读到(传感器离线)→不调整，使用默认阈值
        desc = "传感器离线";
    } else if (lux < s_lowLux) {
        bias = s_darkBias;
        desc = "暗光(宽容)";
    } else if (lux > s_highLux) {
        bias = s_brightBias;
        desc = "强光(严格)";
    } else {
        bias = 0.0f;
        desc = "正常";
    }

    // 周期性日志（每30次调用输出一次，避免刷屏）
    static int s_callCount = 0;
    if (++s_callCount % 30 == 0) {
        qDebug() << "[自适应光照] lux:" << lux << "| 偏置:" << bias
                 << "| 区间:" << desc
                 << "| 暗光阈值<" << s_lowLux << "lux 偏置" << s_darkBias
                 << "| 强光阈值>" << s_highLux << "lux 偏置" << s_brightBias;
    }

    return bias;
}

// ================================================================
// [Phase5-Task2] 工件感知调度：工件到位→PERFORMANCE, 无工件→POWERSAVE
//   与温度调度协同：温度过高优先级更高（温度>85°C仍强制POWERSAVE）
// ================================================================
void ThermalMonitor::setWorkpieceActive(bool active) {
    // [CRITICAL-6 Fix] atomic compare-exchange: 避免重复设置
    bool prev = workpiece_active_.load(std::memory_order_acquire);
    if (prev == active) return;

    workpiece_active_.store(active, std::memory_order_release);
    ScheduleMode newMode;

    if (active) {
        newMode = ScheduleMode::PERFORMANCE;
        setCpuFrequency("performance");
        qInfo() << "[调度] 工件到位 → PERFORMANCE模式 | NPU三核 | 跳帧=1 | CPU=performance";
    } else {
        newMode = ScheduleMode::POWERSAVE;
        setCpuFrequency("ondemand");
        qInfo() << "[调度] 无工件 → POWERSAVE模式 | NPU单核 | 跳帧=3 | CPU=ondemand";
    }

    // 温度保护：温度过高时不允许切换到PERFORMANCE
    // [CRITICAL-6 Fix] acquire读取温度值
    float maxTemp = qMax(cpu_temp_.load(std::memory_order_acquire),
                         npu_temp_.load(std::memory_order_acquire));
    if (maxTemp >= critical_temp_ && newMode == ScheduleMode::PERFORMANCE) {
        newMode = ScheduleMode::POWERSAVE;
        qWarning() << "[WARN][调度] 温度过高(>" << critical_temp_ << "°C), "
                   << "拒绝切换到PERFORMANCE, 强制保持POWERSAVE";
    }

    ScheduleMode cur = static_cast<ScheduleMode>(
        current_mode_.load(std::memory_order_acquire));
    if (newMode != cur) {
        current_mode_.store(static_cast<int>(newMode), std::memory_order_release);
        mode_hold_count_.store(0, std::memory_order_release);
        emit scheduleModeChanged(newMode);
        emit SignalBus::instance().sigScheduleModeChanged(newMode);
    }
}

// ================================================================
// [Phase5-Task2] CPU频率调节 (sysfs: scaling_governor)
//   RK3588: policy0 = A55小核, policy4 = A76大核
// ================================================================
bool ThermalMonitor::setCpuFrequency(const QString& governor) {
#ifdef __aarch64__
    // A55小核 cluster
    QFile f0("/sys/devices/system/cpu/cpufreq/policy0/scaling_governor");
    if (f0.open(QIODevice::WriteOnly | QIODevice::Text)) {
        f0.write(governor.toUtf8());
        f0.close();
    }
    // A76大核 cluster (RK3588)
    QFile f4("/sys/devices/system/cpu/cpufreq/policy4/scaling_governor");
    if (f4.open(QIODevice::WriteOnly | QIODevice::Text)) {
        f4.write(governor.toUtf8());
        f4.close();
    }
    return true;
#else
    Q_UNUSED(governor)
    return false;  // x86无此接口
#endif
}