#ifndef SETTINGS_PAGE_H
#define SETTINGS_PAGE_H

#include <QWidget>
#include <QPushButton>
#include <QLineEdit>
#include <QSpinBox>
#include <QDoubleSpinBox>
#include <QGroupBox>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QCheckBox>
#include <QByteArray>

// 前向声明（完整定义在 data_structs.h，仅供 .cpp 使用）
struct ROIConfig;

// 系统设置页
class SettingsPage : public QWidget {
    Q_OBJECT
public:
    explicit SettingsPage(QWidget *parent = nullptr);

signals:
    // 序列化后的 ROI 配置（由信号槽传递字节流）
    void roiChanged(const QByteArray& roiData);
    void thresholdChanged(float confThreshold, float nmsThreshold);
    /* P0: 分类别阈值变更(实时生效, 无需重启) */
    void perClassThresholdChanged(float scratch, float chip, float stain);
    void settingsSaved();

private slots:
    void onSaveClicked();

private:
    void setupUi();
    void loadSettings();

    // 模型设置
    QLineEdit* model_path_edit_;
    QDoubleSpinBox* conf_threshold_spin_;       /* 全局兜底阈值 */
    QDoubleSpinBox* scratch_threshold_spin_;    /* P0: 划痕阈值 */
    QDoubleSpinBox* chip_threshold_spin_;       /* P0: 崩边阈值 */
    QDoubleSpinBox* stain_threshold_spin_;      /* P0: 锈蚀阈值 */
    QDoubleSpinBox* nms_threshold_spin_;
    QSpinBox* npu_core_spin_;
    QSpinBox* skip_frame_spin_;

    // ROI设置
    QCheckBox* roi_enable_check_;
    QSpinBox* roi_x_spin_;
    QSpinBox* roi_y_spin_;
    QSpinBox* roi_width_spin_;
    QSpinBox* roi_height_spin_;

    // 温度告警设置
    QDoubleSpinBox* warning_temp_spin_;
    QDoubleSpinBox* critical_temp_spin_;

    QPushButton* save_btn_;
};

#endif // SETTINGS_PAGE_H
