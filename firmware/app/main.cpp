#include <QApplication>
#include <QMessageBox>
#include <QDebug>
#include <QFile>
#include <QDir>
#include <QScreen>
#include <QGuiApplication>
#include <QFileInfo>
#include "ui/uivideowidget.h"
#include "utils/logger.h"
#include "utils/config_manager.h"
#include "utils/db_manager.h"
#include "utils/crash_handler.h"
#include "common/data_structs.h"
#include "common/shared_buffer.h"
#ifdef __aarch64__
#include "engine/yolov8.h"  // [P0-Fault1-Fix] 启动自检: 校验模型类别数
#endif

// [M-3 Fix] 配置目录解析: 优先读取环境变量 APP_CONFIG_DIR，
//   未设置时回退到 bin/../config/ 相对路径布局
static QString resolveConfigDir() {
    QByteArray envDir = qgetenv("APP_CONFIG_DIR");
    if (!envDir.isEmpty()) {
        QString dir = QString::fromLocal8Bit(envDir);
        if (QDir(dir).exists()) {
            qInfo() << "配置目录(环境变量):" << dir;
            return dir;
        }
        qWarning() << "APP_CONFIG_DIR=" << dir << "目录不存在，回退默认路径";
    }
    QString defDir = QCoreApplication::applicationDirPath() + "/../config";
    qInfo() << "配置目录(默认):" << defDir;
    return defDir;
}

int main(int argc, char *argv[]) {
    // 【POSIX串口锁禁用】Qt QSerialPort 在Linux下默认在 /var/lock 创建
    // UUCP锁文件(LCK..ttyS*)，权限不足时报 "Permission error while locking
    // the device"。本项目已用POSIX原生串口替代QSerialPort，设置此环境变量
    // 作为纵深防御，确保任何Qt内部串口锁机制也被禁用。
    qputenv("QT_QPA_NO_SERIAL_LOCK_FILE", "1");

    // 注册崩溃处理
    CrashHandler::install();

    // 高DPI适配（必须在 QApplication 构造前设置）
    // [修复] 禁用Qt高DPI自动缩放 — 嵌入式小屏下AA_EnableHighDpiScaling
    //   会与布局管理器叠加缩放，导致文字溢出控件、标题被遮挡。
    //   改为 showMaximized() 全屏自适应，由布局管理器自动分配控件空间。
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    // QApplication::setAttribute(Qt::AA_EnableHighDpiScaling);
    // QApplication::setAttribute(Qt::AA_UseHighDpiPixmaps);
#endif

    QApplication a(argc, argv);
    a.setApplicationName("DefectDetectionUI2");
    a.setApplicationVersion("2.0.0");
    a.setOrganizationName("IndustrialVision");

    // 注册自定义类型，用于跨线程信号槽传递
    qRegisterMetaType<DetectionBox>("DetectionBox");
    qRegisterMetaType<QList<DetectionBox>>("QList<DetectionBox>");
    qRegisterMetaType<FramePackage>("FramePackage");
    qRegisterMetaType<DefectRecord>("DefectRecord");
    qRegisterMetaType<PerformanceStats>("PerformanceStats");
    qRegisterMetaType<ScheduleMode>("ScheduleMode");
    qRegisterMetaType<DefectLevel>("DefectLevel");

    // 初始化日志 — 修复N-P1-3：从配置文件读取日志目录，默认"logs"
    QString logDir = ConfigManager::instance().getValue("System/LogDir", "logs").toString();
    QDir().mkpath(logDir);  /* 确保目录存在 */
    Logger::init(logDir);
    qInfo() << "========================================";
    qInfo() << " 工业缺陷检测系统 " << APP_VERSION;
#ifdef BUILD_TIMESTAMP
    qInfo() << " 构建时间:" << BUILD_TIMESTAMP;
#endif
    qInfo() << " 平台：" <<
#ifdef __aarch64__
        "ARM64 (RK3588)";
#elif defined(MOCK_MODE)
        "x86_64 (Mock Mode)";
#else
        "x86_64";
#endif
    qInfo() << "========================================";

    // 初始化配置系统
    ConfigManager::instance().getValue("Camera/Width", 1280);
    qInfo() << "配置系统初始化完成";

    // 初始化数据库 — 修复N-P1-3：数据库文件存放到日志目录下
    QString dbPath = logDir + "/defect_data.db";
    if (!DBManager::instance().initDB(dbPath)) {
        qCritical() << "数据库初始化失败";
        QMessageBox::critical(nullptr, "致命错误",
            "数据库初始化失败，请检查磁盘空间和写入权限。\n程序将退出。");
        return -1;
    }
    qInfo() << "数据库初始化完成";

    // P2: 启动自检机制 — 依次校验模型文件/配置文件/NPU驱动/摄像头设备
    // 任何一项不通过即弹窗提示明确原因和排查建议，方便竞赛现场快速定位
    {
        bool selfCheckOk = true;
        QString checkMsg;

        // 1. 模型文件检查
        // [修复] 从配置文件读取模型名(禁止硬编码)，按部署目录布局解析路径:
        //   bin/../model/<name> 例如 /opt/defect-detection/model/best_final_int8.rknn
        QString modelName = ConfigManager::instance()
            .getValue("Model/Path", DEFAULT_MODEL_PATH).toString();  // [Fix I-04] 统一默认路径宏
        QString modelDeployPath = QCoreApplication::applicationDirPath()
            + "/../model/" + QFileInfo(modelName).fileName();
        if (!QFile::exists(modelDeployPath) && !QFile::exists(modelName)) {
            selfCheckOk = false;
            checkMsg += QString("[模型] %1 不存在\n").arg(modelName);
            checkMsg += QString("  已搜索: %1\n").arg(modelDeployPath);
        }

        // 2. 配置文件检查
        // [M-3 Fix] 优先读取 APP_CONFIG_DIR 环境变量，未设置时回退 bin/../config/
        QString configDir = resolveConfigDir();
        if (!QDir(configDir).exists()) {
            selfCheckOk = false;
            checkMsg += QString("[配置] config/ 目录不存在 (%1)\n").arg(configDir);
        }

        // 3. NPU 驱动检查（仅 ARM 平台）
        // [Fix S-11] 扩展扫描D128~D130，兼容不同固件版本的NPU DRM设备节点命名
#ifdef __aarch64__
        {
            bool npuFound = false;
            for (int i = 128; i <= 130; i++) {
                if (QFile::exists(QString("/dev/dri/renderD%1").arg(i))) {
                    npuFound = true;
                    break;
                }
            }
            if (!npuFound) {
                selfCheckOk = false;
                checkMsg += "[NPU] /dev/dri/renderD128~D130 均不存在\n"
                            "  排查: sudo dmesg | grep -i rknpu\n"
                            "  排查: ls -la /dev/dri/renderD*\n"
                            "  驱动: 确认 RKNN SDK 和内核 NPU DRM 驱动已加载\n";
            }
        }
#endif

        // 4. 摄像头设备检查
        QString camDevice = ConfigManager::instance()
            .getValue("Camera/Device", "/dev/video21").toString();
        if (!QFile::exists(camDevice)) {
            checkMsg += QString("[摄像头] %1 不存在，请确认设备连接\n").arg(camDevice);
            // 非致命：x86 Mock 模式无摄像头仍然可用
        }

        // 5. P0: STM32串口通信检查 (非致命, ARM平台下提醒)
#ifdef __aarch64__
        {
            // [Fix M-6] 默认值与peripheral_config.ini保持一致(/dev/ttyS9)
            QString serialPort = ConfigManager::instance()
                .getValue("Serial/Port", "/dev/ttyS9").toString();
            if (!QFile::exists(serialPort)) {
                checkMsg += QString("[STM32] 串口 %1 不存在, 外设控制不可用\n")
                    .arg(serialPort);
                checkMsg += "  排查: ls /dev/ttyS* 或 ls /dev/ttyUSB*\n";
                checkMsg += "  排查: 检查 STM32 供电与接线\n";
                // 非致命: 无STM32时仍可纯视觉推理
            } else {
                qInfo() << "启动自检: STM32串口" << serialPort << "已就绪";
            }
        }
#endif

        // 6. [P0-Fault1-Fix + Fix R2] 模型完整性校验（单次rknn_init完成全部检查）
        //   校验项: 输出类别数(3类) + 归一化参数兼容性(mean/std vs 输入类型)。
        //   [Fix R2] 合并为单次rknn_init→避免重复加载导致NPU驱动资源冲突。
#ifdef __aarch64__
        {
            QString modelPathForCheck = modelName;  // 复用步骤1已解析的模型路径
            if (QFile::exists(modelDeployPath)) {
                modelPathForCheck = modelDeployPath;
            }
            int chkRet = validate_rknn_model_classes(
                modelPathForCheck.toLocal8Bit().constData(), 3);
            if (chkRet == -1) {
                selfCheckOk = false;
                checkMsg += QString("[模型] 加载失败: 无法加载模型文件 %1\n"
                                    "  排查: 1)模型文件是否损坏 2)RKNN SDK版本兼容 "
                                    "3)dmesg | grep rknpu\n")
                    .arg(modelPathForCheck);
            } else if (chkRet == -2) {
                selfCheckOk = false;
                checkMsg += QString("[模型] 类别数不匹配! 代码期望3类(scratch=0,chip=1,stain=2), "
                                    "但模型输出通道数不一致\n"
                                    "  排查: 重新训练/导出模型使类别数=3, "
                                    "或修改engine/yolov8.cpp中g_num_classes\n");
            } else if (chkRet == -3) {
                selfCheckOk = false;
                checkMsg += QString("[模型] 归一化参数不兼容! "
                                    "模型输入类型(FLOAT32)与配置的归一化参数不兼容\n"
                                    "  当前推理代码仅支持 mean=[0,0,0] std=[255,255,255] "
                                    "(x/255.0f归一化)\n"
                                    "  排查: 1)检查 system_config.ini [Model] NormalizeMean/Std 配置\n"
                                    "        2)重新导出RKNN模型使归一化匹配 "
                                    "mean=[0,0,0] std=[255,255,255]\n");
            } else if (chkRet == -5) {
                selfCheckOk = false;
                checkMsg += QString("[模型] 类别数+归一化均不匹配!\n"
                                    "  排查: 确认模型是否为本项目训练导出的 "
                                    "YOLOv8n INT8量化 3类模型\n");
            } else {
                qInfo() << "启动自检: 模型完整性校验通过 (类别数=3类, 归一化兼容)";
            }
        }
#endif

        if (!selfCheckOk) {
            QMessageBox::warning(nullptr, "启动自检失败",
                "以下检查项未通过，请修复后重新启动：\n\n" + checkMsg);
            qCritical() << "启动自检失败:\n" << checkMsg;
            return -1;
        }
        if (!checkMsg.isEmpty()) {
            qInfo() << "启动自检（非致命警告）:\n" << checkMsg;
        }
    }
    // 启动主窗口 — 自适应屏幕分辨率, 避免固定1024x600被小屏裁剪
    Widget w;
    w.setWindowFlags(Qt::FramelessWindowHint);
    // 获取主屏幕可用尺寸, 最小不低于800×480, 最大取屏幕实际分辨率
    QScreen* screen = QGuiApplication::primaryScreen();
    if (screen) {
        QRect avail = screen->availableGeometry();
        int ww = qMax(800, qMin(avail.width(), 1280));
        int wh = qMax(480, qMin(avail.height(), 720));
        w.setFixedSize(ww, wh);
        qInfo() << "屏幕分辨率:" << avail.width() << "x" << avail.height()
                << "→ 窗口:" << ww << "x" << wh;
    } else {
        w.setFixedSize(1024, 600);  /* 屏幕检测失败时兜底 */
    }
    w.show();

    int ret = a.exec();

    qInfo() << "程序正常退出，返回码:" << ret;
    return ret;
}
