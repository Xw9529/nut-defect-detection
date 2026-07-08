#ifndef CONFIG_MANAGER_H
#define CONFIG_MANAGER_H

#include <QObject>
#include <QSettings>
#include <QMutex>

class ConfigManager
{
public:
    static ConfigManager& instance();

    QVariant getValue(const QString &key, const QVariant &defaultValue = QVariant());
    void setValue(const QString &key, const QVariant &value);

    // 热重载：重新读取INI文件，返回true表示成功
    bool reload();

    // 参数范围校验
    static double clampConfidence(double val);
    static int    clampSkipFrame(int val);

    // [P1-Fix] 增强参数校验 — 覆盖阈值/ROI/舵机/模型参数
    static double clampThreshold(double val, const char* paramName,
                                 double safeDefault, double minVal = 0.0, double maxVal = 1.0);
    static int    clampROICoordinate(int val, const char* paramName,
                                     int safeDefault, int maxVal);
    static int    clampServoAngle(int val, const char* paramName, int safeDefault);
    static int    clampNpuCore(int val);

private:
    ConfigManager();
    ~ConfigManager();  // 【修复P1-4】析构函数释放 QSettings 资源
    ConfigManager(const ConfigManager&) = delete;
    ConfigManager& operator=(const ConfigManager&) = delete;
    QSettings *m_settings;
    QMutex m_mutex;
    QString m_configPath;
};

#endif // CONFIG_MANAGER_H