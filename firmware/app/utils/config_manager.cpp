// 【修复P1-4】修复 ConfigManager reload 内存泄漏 + 析构资源回收
#include "config_manager.h"
#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFile>

ConfigManager& ConfigManager::instance() {
    static ConfigManager inst;
    return inst;
}

ConfigManager::ConfigManager()
{
    // [Batch-3 优化] 配置文件加载优先级:
    //   1) 环境变量 APP_CONFIG_DIR  → 竞赛现场自定义路径
    //   2) bin/../config/           → 标准部署布局
    //   3) bin/config/              → 开发布局兜底
    QString envDir = qgetenv("APP_CONFIG_DIR");
    QString envPath;
    if (!envDir.isEmpty()) {
        envPath = envDir + "/system_config.ini";
        if (QFile::exists(envPath)) {
            m_configPath = envPath;
            qInfo() << "[Config] 使用环境变量路径:" << m_configPath;
        } else {
            qWarning() << "[Config] APP_CONFIG_DIR=" << envDir
                       << "但 system_config.ini 不存在, 回退默认路径";
        }
    }

    if (m_configPath.isEmpty()) {
        QString deployPath = QCoreApplication::applicationDirPath()
                           + "/../config/system_config.ini";
        QString devPath    = QCoreApplication::applicationDirPath()
                           + "/config/system_config.ini";
        if (QFile::exists(deployPath)) {
            m_configPath = deployPath;
        } else if (QFile::exists(devPath)) {
            m_configPath = devPath;
        } else {
            m_configPath = deployPath;
            qWarning() << "[Config] 配置文件未找到，使用默认参数运行";
            qWarning() << "  尝试路径1:" << deployPath;
            qWarning() << "  尝试路径2:" << devPath;
            if (!envPath.isEmpty()) {
                qWarning() << "  尝试路径3(环境变量):" << envPath;
            }
        }
    }
    m_settings = new QSettings(m_configPath, QSettings::IniFormat);
    qInfo() << "[Config] 配置加载完成:" << m_configPath;
}

ConfigManager::~ConfigManager() {
    // 【修复P1-4】析构函数补充资源释放，确保单例销毁时 QSettings 完整回收
    if (m_settings) {
        m_settings->sync();
        delete m_settings;
        m_settings = nullptr;
    }
}

double ConfigManager::clampConfidence(double val) {
    if (val < 0.01) return 0.01;
    if (val > 0.99) return 0.99;
    return val;
}

int ConfigManager::clampSkipFrame(int val) {
    if (val < 0)  return 0;
    if (val > 10) return 10;
    return val;
}

// [P1-Fix] 通用阈值参数校验：检测值是否在[minVal, maxVal]范围，越界则降级为安全默认值
double ConfigManager::clampThreshold(double val, const char* paramName,
                                     double safeDefault, double minVal, double maxVal) {
    if (val < minVal || val > maxVal) {
        fprintf(stderr, "[ERROR][Config] %s=%.3f 超出合法范围[%.1f,%.1f], "
                "已降级为安全默认值%.2f, 请检查system_config.ini\n",
                paramName, val, minVal, maxVal, safeDefault);
        return safeDefault;
    }
    return val;
}

// [P1-Fix] ROI坐标/尺寸校验：不能超过相机分辨率上限
int ConfigManager::clampROICoordinate(int val, const char* paramName,
                                      int safeDefault, int maxVal) {
    if (val < 0 || val > maxVal) {
        fprintf(stderr, "[ERROR][Config] %s=%d 超出合法范围[0,%d], "
                "已降级为安全默认值%d\n",
                paramName, val, maxVal, safeDefault);
        return safeDefault;
    }
    return val;
}

// [P1-Fix] 舵机角度校验：必须在[0, 180]物理范围内
int ConfigManager::clampServoAngle(int val, const char* paramName, int safeDefault) {
    if (val < 0 || val > 180) {
        fprintf(stderr, "[ERROR][Config] %s=%d 超出舵机物理范围[0,180], "
                "已降级为安全默认值%d°\n",
                paramName, val, safeDefault);
        return safeDefault;
    }
    return val;
}

// [P1-Fix] NPU核心数校验：仅支持1/2/3核模式
int ConfigManager::clampNpuCore(int val) {
    if (val < 1 || val > 3) {
        fprintf(stderr, "[ERROR][Config] NpuCoreNum=%d 非法(仅支持1/2/3), "
                "已降级为默认值3(三核并行)\n", val);
        return 3;
    }
    return val;
}

bool ConfigManager::reload() {
    QMutexLocker locker(&m_mutex);
    // 【修复P1-4】先 delete 旧 QSettings 再新建，避免每次 reload 泄漏一个对象
    if (m_settings) {
        m_settings->sync();
        delete m_settings;
        m_settings = nullptr;
    }
    m_settings = new QSettings(m_configPath, QSettings::IniFormat);
    return m_settings->status() == QSettings::NoError;
}

QVariant ConfigManager::getValue(const QString &key, const QVariant &defaultValue)
{
    QMutexLocker locker(&m_mutex);
    /* 修复P1-14：尊重调用者传入的defaultValue而非硬编码设备路径。
     *   旧实现对Camera/Device键硬编码返回"/dev/video21"，静默忽略调用者的默认值。
     *   修复后：若INI文件有配置则返回INI值，否则返回调用者提供的defaultValue。
     *   这允许不同部署环境通过代码传入不同的默认设备节点。 */
    return m_settings->value(key, defaultValue);
}

void ConfigManager::setValue(const QString &key, const QVariant &value)
{
    QMutexLocker locker(&m_mutex);
    m_settings->setValue(key, value);
    m_settings->sync(); // 立即写入磁盘
}
