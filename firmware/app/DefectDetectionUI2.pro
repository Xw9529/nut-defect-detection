# =====================================================================
# DefectDetectionUI2.pro — 工业缺陷检测系统 Qt5 工程文件
#
# 飞凌ELFBOARD RK3588 官方三层解耦架构:
#   Layer 1 (Q_OBJECT .h): 仅Qt头文件 + 前置声明 + QByteArray信号
#   Layer 2 (无Q_OBJECT):  自由STL/硬件头 + 序列化工具函数
#   Layer 3 (工程构建):   纯净配置，分平台隔离编译
#
# 双模式编译:
#   - RK3588 ARM64:  qmake CONFIG+=rk3588 && make -j$(nproc)
#   - x86_64 Mock:   qmake CONFIG+=mock && make -j$(nproc)
# =====================================================================

# ==================== 1. 基础配置（双平台共用） ====================
# 国赛冲刺：构建信息自动注入 — 编译时间戳 + 版本号
# [BuildFix] 编译错误修复: date格式字符串含空格时$$system()传参会被shell拆分为多参数
#   原写法: date "+%Y-%m-%d %H:%M:%S" → shell解析为 date "+%Y-%m-%d" "%H:%M:%S"
#   修复: 空格改为下划线, 避免qmake→shell嵌套引号解析歧义
BUILD_TIME = $$system(date +%Y-%m-%d_%H:%M:%S)
DEFINES += BUILD_TIMESTAMP=\\\"$$BUILD_TIME\\\"
DEFINES += APP_VERSION=\\\"v2.1-competition\\\"
QT          += core gui widgets sql serialport
TARGET       = DefectDetectionUI2
TEMPLATE     = app
CONFIG      += c++17
CONFIG      -= app_bundle

# 抑制 Qt5.15 中 Qt6 迁移 API 弃用告警
DEFINES     += QT_DISABLE_DEPRECATED_BEFORE=0x050F00

# ==================== moc GCC11+ 系统预处理器兼容方案 ====================
#
# 原理:
#   Qt5 moc 内置预处理器仅支持 C++98 子集，无法解析 GCC11+ libstdc++ 中的
#   noexcept、constexpr 模板、右值引用、折叠表达式等现代 C++ 语法。
#   -p 标志指示 moc 放弃内置预处理器，改为调用系统 GCC -E 执行完整预编译。
#   GCC 作为编译器原生理解全部 C++17，预处理输出是完整合法的 token 流，
#   moc 解析器可安全从中提取 Q_OBJECT 类的信号/槽/属性元信息。
#
# 双保险注入机制:
#   机制1 (硬保证): 将 -p 直接嵌入 QMAKE_MOC 变量值。
#       每条 moc 命令使用 $$QMAKE_MOC 作为可执行文件路径，
#       QMAKE_MOC="/usr/lib/qt5/bin/moc -p" → Makefile 中每条 moc 调用
#       必然包含 -p，无论 mkspecs 默认模板是否引用 QMAKE_MOCFLAGS。
#   机制2 (补充): 设置 QMAKE_MOCFLAGS += -p。
#       部分 Qt5 mkspecs 的 moc_command 模板包含 $$QMAKE_MOCFLAGS，
#       此变量作为第二重保障。
#
# 无 --include 桩文件、无 _GLIBCXX_* 屏蔽宏、不修改系统 STL 头。
# Qt 官方 -p 参数 + GCC 完整预编译 = 适配 GCC10~GCC13，编译器升级零维护。

# 机制1: 保存原始 moc 路径，将 -p 嵌入 QMAKE_MOC（硬保证每条 moc 命令携带 -p）
MOC_BIN = $$QMAKE_MOC
QMAKE_MOC = $$MOC_BIN -p

# 机制2: 补充设置 QMAKE_MOCFLAGS（兼容引用此变量的 mkspecs 模板）
QMAKE_MOCFLAGS += -p

# ==================== 2. 平台识别与双模式分支 ====================

contains(CONFIG, rk3588) {
    # ========== RK3588 ARM64 真机模式 ==========
    DEFINES     += __aarch64__
    DEFINES     += RK3588_PLATFORM

    DESTDIR      = $$PWD/bin/rk3588
    OBJECTS_DIR  = $$PWD/obj/rk3588
    MOC_DIR      = $$PWD/moc/rk3588
    RCC_DIR      = $$PWD/rcc/rk3588
    UI_DIR       = $$PWD/ui_gen/rk3588

    message("========================================")
    message(" Building for RK3588 ARM64 (native)")
    message("========================================")

    # RK3588 编译警告: 禁止将非POD联合体/匿名结构体等视为错误
    QMAKE_CXXFLAGS += -Wno-error=pedantic

    # ==================== 3. 头文件搜索路径 ====================
    INCLUDEPATH += $$PWD
    INCLUDEPATH += $$PWD/common
    INCLUDEPATH += $$PWD/threads
    INCLUDEPATH += $$PWD/engine
    INCLUDEPATH += $$PWD/ui
    INCLUDEPATH += $$PWD/utils

    # ==================== 4. OpenCV（RK3588 板载库） ====================
    INCLUDEPATH += /usr/include/opencv4
    LIBS += -lopencv_core -lopencv_imgproc -lopencv_highgui -lopencv_videoio

    # ==================== 5. RK3588 专属 SDK ====================
    # 5a. RKNN API: 头文件 /usr/include/rknn_api.h + 动态库 /usr/lib/librknnrt.so
    INCLUDEPATH += /usr/include
    LIBS += -lrknnrt

    # 5b. RGA 2D 加速器: 优先 pkg-config 自动检测, 失败时回退手动搜索
    CONFIG += link_pkgconfig
    packagesExist(librga) {
        PKGCONFIG += librga
        message("RGA: pkg-config 自动配置成功")
    } else {
        # 手动回退: 按优先级搜索常见 im2d.h 路径
        exists(/usr/include/rga/im2d.h) {
            INCLUDEPATH += /usr/include/rga
            LIBS += -lrga
            message("RGA: 手动配置 /usr/include/rga")
        } else:exists(/usr/local/include/rga/im2d.h) {
            INCLUDEPATH += /usr/local/include/rga
            LIBS += -lrga
            message("RGA: 手动配置 /usr/local/include/rga")
        } else:exists(/usr/include/im2d.h) {
            LIBS += -lrga
            message("RGA: 手动配置 /usr/include (im2d.h 在系统路径)")
        } else {
            warning("========================================")
            warning(" RGA: im2d.h 未找到!                  ")
            warning(" 安装: sudo apt install librga-dev      ")
            warning(" 或从: github.com/rockchip-linux/linux-rga")
            warning(" RGA 硬件加速将不可用, 降级为 CPU 处理")
            warning("========================================")
            DEFINES += NO_LIBRGA
        }
    }

} else {
    # ========== x86_64 Mock 模拟模式 ==========
    DEFINES     += MOCK_MODE

    DESTDIR      = $$PWD/bin/x86_64
    OBJECTS_DIR  = $$PWD/obj/x86_64
    MOC_DIR      = $$PWD/moc/x86_64
    RCC_DIR      = $$PWD/rcc/x86_64
    UI_DIR       = $$PWD/ui_gen/x86_64

    message("========================================")
    message(" Building for x86_64 (Mock Mode)")
    message("========================================")

    # ==================== 3. 头文件搜索路径 ====================
    INCLUDEPATH += $$PWD
    INCLUDEPATH += $$PWD/common
    INCLUDEPATH += $$PWD/threads
    INCLUDEPATH += $$PWD/engine
    INCLUDEPATH += $$PWD/ui
    INCLUDEPATH += $$PWD/utils

    # ==================== 4. OpenCV（x86 开发机安装路径） ====================
    INCLUDEPATH += /usr/include/opencv4
    LIBS += -lopencv_core -lopencv_imgproc -lopencv_highgui -lopencv_videoio

    # ==================== 5. Mock模式增加模拟引擎编译 ====================
    SOURCES += engine/mock_engine.cpp
    HEADERS += engine/mock_engine.h
}

# ==================== 6. 源文件列表（双平台共用） ====================

SOURCES += \
    main.cpp \
    common/signal_bus.cpp \
    common/serialization_utils.cpp \
    ui/videowidget.cpp \
    ui/uivideowidget.cpp \
    ui/monitor_page.cpp \
    ui/history_page.cpp \
    ui/settings_page.cpp \
    ui/rga_render.cpp \
    threads/camerathread.cpp \
    threads/preprocess_thread.cpp \
    threads/detectionthread.cpp \
    threads/postprocess_thread.cpp \
    threads/workpiece_state.cpp \
    engine/image_utils.cpp \
    engine/file_utils.cpp \
    utils/logger.cpp \
    utils/config_manager.cpp \
    utils/db_manager.cpp \
    utils/crash_handler.cpp \
    utils/thermal_monitor.cpp \
    utils/defect_tracker.cpp \
    utils/serial_peripheral_ctrl.cpp \
    utils/thread_wdt.cpp \
    utils/rga_utils.cpp

HEADERS += \
    common/enum_types.h \
    common/data_structs.h \
    common/shared_buffer.h \
    common/signal_bus.h \
    common/error_codes.h \
    common/serialization_utils.h \
    ui/videowidget.h \
    ui/uivideowidget.h \
    ui/monitor_page.h \
    ui/history_page.h \
    ui/settings_page.h \
    ui/rga_render.h \
    threads/camerathread.h \
    threads/preprocess_thread.h \
    threads/detectionthread.h \
    threads/postprocess_thread.h \
    threads/workpiece_state.h \
    engine/base_infer_engine.h \
    engine/image_utils.h \
    engine/file_utils.h \
    utils/logger.h \
    utils/config_manager.h \
    utils/db_manager.h \
    utils/crash_handler.h \
    utils/thermal_monitor.h \
    utils/defect_tracker.h \
    utils/serial_peripheral_ctrl.h \
    utils/thread_wdt.h \
    utils/rga_utils.h

# ==================== 7. RKNN 推理引擎（仅非Mock模式编译） ====================
# [FIX] RKNN SDK 仅提供 ARM64 架库（librknnrt.so），x86_64 平台无对应库。
#       Mock 模式下排除所有 RKNN 相关源文件，避免链接阶段 rknn_init/rknn_run
#       等符号未定义错误。Mock 模式使用 mock_engine.cpp 替代推理功能。
!contains(DEFINES, MOCK_MODE) {
    SOURCES += \
        engine/rknn_engine.cpp \
        engine/yolov8.cpp \
        engine/rknn_infer.cpp

    HEADERS += \
        engine/rknn_engine.h \
        engine/rknn_app_context.h \
        engine/yolov8.h \
        engine/rknn_infer.h
}

# ==================== 8. [白盒验证] test_inference 独立测试工具 ====================
# 编译: qmake CONFIG+=rk3588 && make test_inference
# 用法: ./bin/rk3588/test_inference model/best_final_int8.rknn test.jpg ./output/
#
# 100%复用正式代码的预处理/推理/后处理函数，不做任何简化
!contains(DEFINES, MOCK_MODE) {
    test_inference {
        TEMPLATE = app
        TARGET   = test_inference
        QT      += core gui  # QImage需要gui模块

        SOURCES += engine/test_inference.cpp

        # test_inference 的主函数定义在 test_inference.cpp 中,
        # 需要排除 main.cpp (否则 main() 冲突)
        SOURCES -= main.cpp

        message("========================================")
        message(" Building: test_inference (离线验证工具)")
        message("========================================")
    }
}
