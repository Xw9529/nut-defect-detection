#include "settings_page.h"
#include "utils/config_manager.h"
#include "common/data_structs.h"
#include "common/serialization_utils.h"
#include <QMessageBox>
#include <QFileDialog>

SettingsPage::SettingsPage(QWidget *parent)
    : QWidget(parent)
{
    setupUi();
    loadSettings();
}

void SettingsPage::setupUi() {
    QVBoxLayout* main_layout = new QVBoxLayout(this);
    main_layout->setSpacing(6);
    main_layout->setContentsMargins(10, 8, 10, 8);

    // 标题
    QLabel* title = new QLabel("系统设置");
    title->setStyleSheet("font-size: 15px; font-weight: bold; color: #333;");
    main_layout->addWidget(title);

    // 模型设置
    QGroupBox* model_box = new QGroupBox("推理模型设置");
    model_box->setStyleSheet("QGroupBox { font-weight: bold; padding: 8px; border: 1px solid #ddd; border-radius: 6px; }");
    QGridLayout* model_layout = new QGridLayout(model_box);

    model_layout->addWidget(new QLabel("模型路径："), 0, 0);
    model_path_edit_ = new QLineEdit();
    model_path_edit_->setPlaceholderText("选择RKNN模型文件");
    model_layout->addWidget(model_path_edit_, 0, 1);

    model_layout->addWidget(new QLabel("全局置信度(兜底)："), 1, 0);
    conf_threshold_spin_ = new QDoubleSpinBox();
    conf_threshold_spin_->setRange(0.1, 0.99);
    conf_threshold_spin_->setSingleStep(0.05);
    conf_threshold_spin_->setValue(0.50);  // Audit Fix: [P2-1] 与system_config.ini ConfThreshold=0.50一致
    model_layout->addWidget(conf_threshold_spin_, 1, 1);

    /* P0: 分类别独立阈值 — 实时生效无需重启 */
    model_layout->addWidget(new QLabel("划痕阈值(0)："), 2, 0);
    scratch_threshold_spin_ = new QDoubleSpinBox();
    scratch_threshold_spin_->setRange(0.1, 0.99);
    scratch_threshold_spin_->setSingleStep(0.02);
    scratch_threshold_spin_->setValue(0.55);  // Audit Fix: [P2-1] 与system_config.ini ConfThresholdScratch=0.55一致
    scratch_threshold_spin_->setToolTip("class_id=0 划痕类置信度阈值，值越高误检越少但漏检越多");
    model_layout->addWidget(scratch_threshold_spin_, 2, 1);

    model_layout->addWidget(new QLabel("崩边阈值(1)："), 3, 0);
    chip_threshold_spin_ = new QDoubleSpinBox();
    chip_threshold_spin_->setRange(0.1, 0.99);
    chip_threshold_spin_->setSingleStep(0.02);
    chip_threshold_spin_->setValue(0.50);  // Audit Fix: [P2-1] 与system_config.ini ConfThresholdChip=0.50一致
    chip_threshold_spin_->setToolTip("class_id=1 崩边类置信度阈值");
    model_layout->addWidget(chip_threshold_spin_, 3, 1);

    model_layout->addWidget(new QLabel("锈蚀阈值(2)："), 4, 0);
    stain_threshold_spin_ = new QDoubleSpinBox();
    stain_threshold_spin_->setRange(0.1, 0.99);
    stain_threshold_spin_->setSingleStep(0.02);
    stain_threshold_spin_->setValue(0.55);  // Audit Fix: [P2-1] 与system_config.ini ConfThresholdStain=0.55一致
    stain_threshold_spin_->setToolTip("class_id=2 锈蚀/污渍类置信度阈值");
    model_layout->addWidget(stain_threshold_spin_, 4, 1);

    model_layout->addWidget(new QLabel("NMS阈值："), 5, 0);
    nms_threshold_spin_ = new QDoubleSpinBox();
    nms_threshold_spin_->setRange(0.1, 0.9);
    nms_threshold_spin_->setSingleStep(0.05);
    nms_threshold_spin_->setValue(0.45);
    model_layout->addWidget(nms_threshold_spin_, 5, 1);

    model_layout->addWidget(new QLabel("NPU核心数："), 6, 0);
    npu_core_spin_ = new QSpinBox();
    npu_core_spin_->setRange(1, 3);
    npu_core_spin_->setValue(3);
    model_layout->addWidget(npu_core_spin_, 6, 1);

    model_layout->addWidget(new QLabel("跳帧数："), 7, 0);
    skip_frame_spin_ = new QSpinBox();
    skip_frame_spin_->setRange(1, 10);
    skip_frame_spin_->setValue(2);
    skip_frame_spin_->setToolTip("每N帧推理一次，数值越大帧率越高但检测灵敏度降低");
    model_layout->addWidget(skip_frame_spin_, 7, 1);

    main_layout->addWidget(model_box);

    // ROI设置
    QGroupBox* roi_box = new QGroupBox("ROI感兴趣区域设置");
    roi_box->setStyleSheet("QGroupBox { font-weight: bold; padding: 8px; border: 1px solid #ddd; border-radius: 6px; }");
    QGridLayout* roi_layout = new QGridLayout(roi_box);

    roi_enable_check_ = new QCheckBox("启用ROI检测");
    roi_layout->addWidget(roi_enable_check_, 0, 0, 1, 2);

    roi_layout->addWidget(new QLabel("X坐标："), 1, 0);
    roi_x_spin_ = new QSpinBox();
    roi_x_spin_->setRange(0, 1920);
    roi_x_spin_->setValue(0);
    roi_layout->addWidget(roi_x_spin_, 1, 1);

    roi_layout->addWidget(new QLabel("Y坐标："), 2, 0);
    roi_y_spin_ = new QSpinBox();
    roi_y_spin_->setRange(0, 1080);
    roi_y_spin_->setValue(0);
    roi_layout->addWidget(roi_y_spin_, 2, 1);

    roi_layout->addWidget(new QLabel("宽度："), 3, 0);
    roi_width_spin_ = new QSpinBox();
    roi_width_spin_->setRange(100, 1920);
    roi_width_spin_->setValue(1280);
    roi_layout->addWidget(roi_width_spin_, 3, 1);

    roi_layout->addWidget(new QLabel("高度："), 4, 0);
    roi_height_spin_ = new QSpinBox();
    roi_height_spin_->setRange(100, 1080);
    roi_height_spin_->setValue(720);
    roi_layout->addWidget(roi_height_spin_, 4, 1);

    main_layout->addWidget(roi_box);

    // 温度设置
    QGroupBox* temp_box = new QGroupBox("温度告警设置");
    temp_box->setStyleSheet("QGroupBox { font-weight: bold; padding: 8px; border: 1px solid #ddd; border-radius: 6px; }");
    QGridLayout* temp_layout = new QGridLayout(temp_box);

    temp_layout->addWidget(new QLabel("预警温度(℃)："), 0, 0);
    warning_temp_spin_ = new QDoubleSpinBox();
    warning_temp_spin_->setRange(50, 90);
    warning_temp_spin_->setValue(75);
    temp_layout->addWidget(warning_temp_spin_, 0, 1);

    temp_layout->addWidget(new QLabel("严重温度(℃)："), 1, 0);
    critical_temp_spin_ = new QDoubleSpinBox();
    critical_temp_spin_->setRange(60, 100);
    critical_temp_spin_->setValue(85);
    temp_layout->addWidget(critical_temp_spin_, 1, 1);

    main_layout->addWidget(temp_box);

    // 保存按钮
    save_btn_ = new QPushButton("保存设置");
    save_btn_->setStyleSheet("QPushButton { padding: 8px 24px; background-color: #2E8B57; color: white; border-radius: 6px; font-size: 13px; font-weight: bold; }");
    connect(save_btn_, &QPushButton::clicked, this, &SettingsPage::onSaveClicked);

    QHBoxLayout* btn_layout = new QHBoxLayout();
    btn_layout->addStretch();
    btn_layout->addWidget(save_btn_);
    btn_layout->addStretch();
    main_layout->addLayout(btn_layout);

    main_layout->addStretch();
}

void SettingsPage::loadSettings() {
    ConfigManager& config = ConfigManager::instance();

    model_path_edit_->setText(config.getValue("Model/Path", "best_final_int8.rknn").toString());
    float conf = config.getValue("Model/ConfThreshold", 0.35f).toFloat();
    conf_threshold_spin_->setValue(conf);
    scratch_threshold_spin_->setValue(config.getValue("Model/ConfThresholdScratch", conf).toFloat());
    chip_threshold_spin_->setValue(config.getValue("Model/ConfThresholdChip", conf).toFloat());
    stain_threshold_spin_->setValue(config.getValue("Model/ConfThresholdStain", conf).toFloat());
    nms_threshold_spin_->setValue(config.getValue("Model/NmsThreshold", 0.45).toFloat());
    npu_core_spin_->setValue(config.getValue("Model/NpuCoreNum", 3).toInt());
    skip_frame_spin_->setValue(config.getValue("Model/SkipFrame", 2).toInt());

    /* P0: 分类别阈值实时调节 — 值变化立即调用init_per_class_thresholds */
    auto emitPerClass = [this]() {
        emit perClassThresholdChanged(
            (float)scratch_threshold_spin_->value(),
            (float)chip_threshold_spin_->value(),
            (float)stain_threshold_spin_->value());
    };
    connect(scratch_threshold_spin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            this, [emitPerClass](double) { emitPerClass(); });
    connect(chip_threshold_spin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            this, [emitPerClass](double) { emitPerClass(); });
    connect(stain_threshold_spin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            this, [emitPerClass](double) { emitPerClass(); });

    roi_enable_check_->setChecked(config.getValue("ROI/Enable", false).toBool());
    roi_x_spin_->setValue(config.getValue("ROI/X", 0).toInt());
    roi_y_spin_->setValue(config.getValue("ROI/Y", 0).toInt());
    roi_width_spin_->setValue(config.getValue("ROI/Width", 1280).toInt());
    roi_height_spin_->setValue(config.getValue("ROI/Height", 720).toInt());

    /* 修复N-P1-2：统一键名与system_config.ini一致(TempWarningThreshold/TempCriticalThreshold) */
    warning_temp_spin_->setValue(config.getValue("System/TempWarningThreshold", 75).toFloat());
    critical_temp_spin_->setValue(config.getValue("System/TempCriticalThreshold", 85).toFloat());
}

void SettingsPage::onSaveClicked() {
    ConfigManager& config = ConfigManager::instance();

    config.setValue("Model/Path", model_path_edit_->text());
    config.setValue("Model/ConfThreshold",
        ConfigManager::clampConfidence(conf_threshold_spin_->value()));
    /* P0: 分类别阈值持久化 */
    config.setValue("Model/ConfThresholdScratch",
        ConfigManager::clampConfidence(scratch_threshold_spin_->value()));
    config.setValue("Model/ConfThresholdChip",
        ConfigManager::clampConfidence(chip_threshold_spin_->value()));
    config.setValue("Model/ConfThresholdStain",
        ConfigManager::clampConfidence(stain_threshold_spin_->value()));
    config.setValue("Model/NmsThreshold",
        ConfigManager::clampConfidence(nms_threshold_spin_->value()));
    config.setValue("Model/NpuCoreNum", npu_core_spin_->value());
    config.setValue("Model/SkipFrame",
        ConfigManager::clampSkipFrame(skip_frame_spin_->value()));

    config.setValue("ROI/Enable", roi_enable_check_->isChecked());
    config.setValue("ROI/X", roi_x_spin_->value());
    config.setValue("ROI/Y", roi_y_spin_->value());
    config.setValue("ROI/Width", roi_width_spin_->value());
    config.setValue("ROI/Height", roi_height_spin_->value());

    /* 修复N-P1-2：统一键名与system_config.ini一致 */
    config.setValue("System/TempWarningThreshold", warning_temp_spin_->value());
    config.setValue("System/TempCriticalThreshold", critical_temp_spin_->value());

    // 发送变更信号（序列化 ROI 配置为字节流）
    ROIConfig roi;
    roi.enable = roi_enable_check_->isChecked();
    roi.x = roi_x_spin_->value();
    roi.y = roi_y_spin_->value();
    roi.width = roi_width_spin_->value();
    roi.height = roi_height_spin_->value();
    emit roiChanged(roiConfigToBytes(roi));

    emit thresholdChanged(conf_threshold_spin_->value(), nms_threshold_spin_->value());
    emit settingsSaved();

    // 热重载配置 → 检测链路即时生效
    config.reload();
    QMessageBox::information(this, "成功", "设置已保存并即时生效");
}
