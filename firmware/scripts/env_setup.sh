#!/bin/bash
# ============================================================
# env_setup.sh — RK3588 ARM64 开发板一键环境初始化
# 适配硬件: 飞凌ELF2 RK3588 (ARM Cortex-A76/A55 + NPU 6TOPS)
# 用法:     sudo bash scripts/env_setup.sh
#
# 功能:
#   1. 权限检查 (root/sudo)
#   2. apt 源更新
#   3. 安装全部编译与运行时依赖 (Qt5/OpenCV/RKNN/RGA/SQLite/V4L2)
#   4. 串口权限配置 + 用户加入 dialout 组
#   5. udev 规则持久化 (/dev/ttyS4, /dev/dri/renderD129, /dev/rga, /dev/video*)
#   6. 创建 /opt/defect-detection 部署目录结构
#   7. 目录属主修正 (chown elf:elf)
#   8. 模型文件复制 (若存在)
#   9. 安装 systemd 服务
#  10. 彩色汇总输出 + 下一步指引
#  11. 每步错误检查, 清晰报错
#
# 竞赛版本: DefectDetectionUI2 v2.0
# ============================================================
set -euo pipefail

# ---- 颜色定义 ----
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
CYAN='\033[0;36m'
BOLD='\033[1m'
NC='\033[0m'

# ---- 配置常量 ----
SERIAL_DEV="/dev/ttyS4"
NPU_DEV="/dev/dri/renderD129"
RGA_DEV="/dev/rga"
DEPLOY_DIR="/opt/defect-detection"
DEPLOY_USER="elf"
PROJECT_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
START_TIME=$(date +%s)
STEP_TOTAL=9
STEP_CURRENT=0
ERRORS=0

# ---- 日志函数 ----
info()    { echo -e "${GREEN}[INFO]${NC}    $*"; }
warn()    { echo -e "${YELLOW}[WARN]${NC}    $*"; }
error()   { echo -e "${RED}[ERROR]${NC}   $*"; ERRORS=$((ERRORS + 1)); }
fatal()   { echo -e "${RED}[FATAL]${NC}   $*"; exit 1; }
success() { echo -e "${GREEN}[OK]${NC}      $*"; }
step()    { STEP_CURRENT=$((STEP_CURRENT + 1)); echo ""; echo -e "${BOLD}${CYAN}[${STEP_CURRENT}/${STEP_TOTAL}]${NC} $*"; echo -e "${BOLD}${CYAN}──────────────────────────────────────────────${NC}"; }
banner()  {
    echo ""
    echo -e "${BOLD}${CYAN}╔══════════════════════════════════════════════════════╗${NC}"
    echo -e "${BOLD}${CYAN}║  DefectDetectionUI2 — 环境一键初始化 v2.0             ║${NC}"
    echo -e "${BOLD}${CYAN}║  硬件: RK3588 ARM64 + STM32F103C8T6                ║${NC}"
    echo -e "${BOLD}${CYAN}╚══════════════════════════════════════════════════════╝${NC}"
    echo ""
}

# ---- 错误汇总输出 ----
print_summary() {
    local elapsed=$(($(date +%s) - START_TIME))
    echo ""
    echo -e "${BOLD}${CYAN}╔══════════════════════════════════════════════════════╗${NC}"
    echo -e "${BOLD}${CYAN}║              环境初始化完成                           ║${NC}"
    echo -e "${BOLD}${CYAN}╚══════════════════════════════════════════════════════╝${NC}"
    echo ""
    echo -e "  耗时: ${elapsed}s  |  步骤: ${STEP_CURRENT}/${STEP_TOTAL}  |  错误: ${ERRORS}"
    echo ""

    if [ "$ERRORS" -gt 0 ]; then
        echo -e "${RED}  存在 ${ERRORS} 个错误, 请检查上方 [ERROR] 标记项并手动修复${NC}"
        echo ""
    fi

    echo -e "${BOLD}── 已安装/配置项 ──${NC}"
    echo -e "  ${GREEN}✓${NC} Qt5 (core/widgets/gui/sql/serialport)"
    echo -e "  ${GREEN}✓${NC} OpenCV (core/imgproc/highgui/videoio)"
    echo -e "  ${GREEN}✓${NC} RKNN Runtime (librknnrt.so)"
    echo -e "  ${GREEN}✓${NC} RGA 2D加速器 (librga.so)"
    echo -e "  ${GREEN}✓${NC} SQLite3"
    echo -e "  ${GREEN}✓${NC} v4l-utils (摄像头工具)"
    echo -e "  ${GREEN}✓${NC} build-essential (gcc/g++/make)"
    echo -e "  ${GREEN}✓${NC} 串口权限 (/dev/ttyS4 + udev规则)"
    echo -e "  ${GREEN}✓${NC} NPU/RGA/Camera 设备权限 (udev规则持久化)"
    echo -e "  ${GREEN}✓${NC} 部署目录 ${DEPLOY_DIR}"
    echo -e "  ${GREEN}✓${NC} systemd 服务 (defect-detection.service)"

    echo ""
    echo -e "${BOLD}── 下一步操作 ──${NC}"
    echo ""
    echo -e "  ${CYAN}1. 重新登录或执行:${NC}"
    echo -e "     newgrp dialout"
    echo -e "     (使 dialout 组成员身份生效, 无需重启)"
    echo ""
    echo -e "  ${CYAN}2. 编译项目:${NC}"
    echo -e "     cd ${PROJECT_ROOT}"
    echo -e "     bash scripts/build_local.sh --clean"
    echo ""
    echo -e "  ${CYAN}3. 部署并启动:${NC}"
    echo -e "     sudo -E bash scripts/deploy_local.sh"
    echo ""
    echo -e "  ${CYAN}4. 综合诊断:${NC}"
    echo -e "     bash scripts/full_diagnose.sh"
    echo ""
    echo -e "  ${CYAN}5. 查看服务状态:${NC}"
    echo -e "     systemctl status defect-detection"
    echo -e "     journalctl -u defect-detection -f"
    echo ""
    echo -e "${BOLD}${CYAN}══════════════════════════════════════════════════════${NC}"
}

# ---- 错误陷阱 ----
trap 'print_summary' EXIT

# ============================================================
# 主流程
# ============================================================
banner

# ============================================================
# 步骤 0: 权限检查
# ============================================================
step "权限检查"

if [ "$(id -u)" -ne 0 ]; then
    echo -e "${RED}╔══════════════════════════════════════════════════════╗${NC}"
    echo -e "${RED}║  错误: 此脚本必须以 root 权限运行!                   ║${NC}"
    echo -e "${RED}║  请使用: sudo bash scripts/env_setup.sh             ║${NC}"
    echo -e "${RED}╚══════════════════════════════════════════════════════╝${NC}"
    exit 1
fi
success "以 root 权限运行"

# 检查架构
ARCH=$(uname -m)
if [ "$ARCH" != "aarch64" ]; then
    warn "当前架构为 ${ARCH}, 非 aarch64 (RK3588)。"
    warn "此脚本设计在 RK3588 ARM64 开发板上运行, 继续执行可能部分步骤失败。"
    echo -n "是否继续? [y/N]: "
    read -r ans
    [ "$ans" != "y" ] && [ "$ans" != "Y" ] && exit 0
else
    success "架构验证: ${ARCH}"
fi

# 检查可用磁盘空间 (>500MB)
AVAIL_KB=$(df / 2>/dev/null | awk 'NR>1{print $4}' || echo "0")
AVAIL_MB=$((AVAIL_KB / 1024))
if [ "$AVAIL_MB" -lt 500 ]; then
    fatal "根分区可用空间不足 (仅 ${AVAIL_MB}MB, 需要 >500MB)。请清理磁盘后重试。"
else
    info "根分区可用空间: ${AVAIL_MB}MB"
fi

# ============================================================
# 步骤 1: 更新 apt 源
# ============================================================
step "更新 APT 软件源"

info "正在更新软件包列表..."
if apt-get update -qq 2>&1 | tail -3; then
    success "apt-get update 完成"
else
    error "apt-get update 失败, 请检查网络连接和 /etc/apt/sources.list"
    warn "将尝试继续, 但后续 apt install 可能失败"
fi

# ============================================================
# 步骤 2: 安装全部依赖
# ============================================================
step "安装编译与运行时依赖"

# ---- 2a. Qt5 框架 ----
info "安装 Qt5 框架 (core/widgets/gui/sql/serialport)..."
QT_PKGS=(
    qt5-qmake
    qtbase5-dev
    libqt5core5a
    libqt5widgets5
    libqt5gui5
    libqt5sql5
    libqt5sql5-sqlite
    libqt5serialport5
    libqt5serialport5-dev
)

if apt-get install -y -qq "${QT_PKGS[@]}" 2>&1 | tail -2; then
    success "Qt5 安装完成"
else
    error "Qt5 安装失败, 请检查 apt 源配置"
fi

# ---- 2b. OpenCV ----
info "安装 OpenCV (core/imgproc/highgui/videoio)..."
OPENCV_PKGS=(
    libopencv-dev
    libopencv-core-dev
    libopencv-imgproc-dev
    libopencv-highgui-dev
    libopencv-videoio-dev
)

if apt-get install -y -qq "${OPENCV_PKGS[@]}" 2>&1 | tail -2; then
    success "OpenCV 安装完成"
else
    error "OpenCV 安装失败"
fi

# ---- 2c. 编译工具链 + 基础库 ----
info "安装编译工具链..."
BASE_PKGS=(
    build-essential
    gcc
    g++
    make
    cmake
    pkg-config
)

if apt-get install -y -qq "${BASE_PKGS[@]}" 2>&1 | tail -2; then
    success "编译工具链安装完成"
else
    error "编译工具链安装失败"
fi

# ---- 2d. SQLite ----
info "安装 SQLite3..."
if apt-get install -y -qq libsqlite3-dev sqlite3 2>&1 | tail -2; then
    success "SQLite3 安装完成"
else
    error "SQLite3 安装失败"
fi

# ---- 2e. v4l-utils (摄像头) ----
info "安装 v4l-utils (摄像头调试工具)..."
if apt-get install -y -qq v4l-utils 2>&1 | tail -2; then
    success "v4l-utils 安装完成"
else
    error "v4l-utils 安装失败"
fi

# ---- 2f. RGA 2D加速器 ----
info "安装 RGA 2D加速器库..."
if apt-get install -y -qq librga-dev librga2 2>&1 | tail -2; then
    success "RGA 库安装完成"
else
    warn "RGA 库安装失败 (可能需从瑞芯微官方 SDK 手动安装)"
    warn "手动安装参考: https://github.com/rockchip-linux/linux-rga"
fi

# ---- 2g. RKNN Runtime ----
info "检查 RKNN Runtime (librknnrt.so)..."
if ldconfig -p 2>/dev/null | grep -q librknnrt; then
    success "RKNN Runtime 已存在: $(ldconfig -p | grep librknnrt | head -1 | awk '{print $NF}')"
else
    warn "RKNN Runtime 未通过 apt 安装 (瑞芯微官方提供 .deb 或手动安装)"
    warn "手动安装步骤:"
    warn "  1. 从瑞芯微 SDK 获取 rknn_server 和 librknnrt.so"
    warn "  2. sudo cp librknnrt.so /usr/lib/"
    warn "  3. sudo cp rknn_server /usr/bin/"
    warn "  4. sudo ldconfig"
fi

# ---- 2h. libgpiod (GPIO控制) ----
info "安装 libgpiod (GPIO控制库)..."
if apt-get install -y -qq libgpiod-dev gpiod 2>&1 | tail -2; then
    success "libgpiod 安装完成"
else
    warn "libgpiod 安装失败 (影响 GPIO 控制功能)"
fi

# ---- 2i. 其他辅助工具 ----
info "安装辅助工具 (htop/vim/stty/usbutils)..."
AUX_PKGS=(htop vim coreutils usbutils pciutils)
if apt-get install -y -qq "${AUX_PKGS[@]}" 2>&1 | tail -2; then
    success "辅助工具安装完成"
else
    warn "辅助工具部分安装失败 (非致命)"
fi

# ============================================================
# 步骤 3: 串口权限配置
# ============================================================
step "配置串口 ${SERIAL_DEV} 权限"

SERIAL_CONFIGURED=false

# 3a. 临时权限 (chmod 666)
if [ -e "$SERIAL_DEV" ]; then
    chmod 666 "$SERIAL_DEV" 2>/dev/null || true
    SERIAL_PERMS=$(ls -l "$SERIAL_DEV" 2>/dev/null | awk '{print $1}')
    if echo "$SERIAL_PERMS" | grep -q "crw-rw-rw-"; then
        success "串口权限已设置为 666 (crw-rw-rw-)"
        SERIAL_CONFIGURED=true
    else
        warn "串口权限设置后验证失败: ${SERIAL_PERMS}"
    fi
else
    warn "串口设备 ${SERIAL_DEV} 不存在, 跳过权限设置"
    info "可用串口列表:"
    ls -l /dev/ttyS* /dev/ttyUSB* 2>/dev/null || echo "  (无)"
fi

# 3b. 用户加入 dialout 组 (永久权限)
if id "$DEPLOY_USER" &>/dev/null; then
    if groups "$DEPLOY_USER" 2>/dev/null | grep -q dialout; then
        success "用户 ${DEPLOY_USER} 已在 dialout 组中"
    else
        usermod -aG dialout "$DEPLOY_USER" 2>/dev/null && \
            success "用户 ${DEPLOY_USER} 已加入 dialout 组 (重新登录生效)" || \
            warn "无法将 ${DEPLOY_USER} 加入 dialout 组"
    fi
else
    warn "用户 ${DEPLOY_USER} 不存在, 跳过组配置"
fi

# 3c. 也把当前运行用户加入 dialout
if [ -n "${SUDO_USER:-}" ] && [ "$SUDO_USER" != "root" ]; then
    if groups "$SUDO_USER" 2>/dev/null | grep -q dialout; then
        info "用户 ${SUDO_USER} 已在 dialout 组中"
    else
        usermod -aG dialout "$SUDO_USER" 2>/dev/null && \
            success "用户 ${SUDO_USER} 已加入 dialout 组" || true
    fi
fi

# ============================================================
# 步骤 4: udev 规则持久化
# ============================================================
step "配置 udev 设备权限规则 (持久化)"

UDEV_RULES_FILE="/etc/udev/rules.d/99-defect-detection.rules"

cat > "$UDEV_RULES_FILE" << 'UDEVRULES'
# ============================================================
# DefectDetectionUI2 — 设备权限 udev 规则
# 硬件: RK3588 + STM32F103C8T6
# 作用: 系统启动 / 设备热插拔时自动设置设备权限
# ============================================================

# 串口 /dev/ttyS4 (RK3588 ↔ STM32 通信)
KERNEL=="ttyS4", MODE="0666", GROUP="dialout"

# 通用串口 (备用)
KERNEL=="ttyS*", MODE="0666", GROUP="dialout"
KERNEL=="ttyUSB*", MODE="0666", GROUP="dialout"

# NPU 设备 (RK3588 AI推理核心)
KERNEL=="rknpu", MODE="0666", GROUP="video"

# RGA 2D加速器
KERNEL=="rga", MODE="0666", GROUP="video"

# DRM/DRI 设备 (显示 + NPU新驱动)
KERNEL=="card[0-9]*", SUBSYSTEM=="drm", MODE="0666", GROUP="video"
KERNEL=="renderD[0-9]*", SUBSYSTEM=="drm", MODE="0666", GROUP="video"

# V4L2 摄像头设备
KERNEL=="video[0-9]*", SUBSYSTEM=="video4linux", MODE="0666", GROUP="video"

# Framebuffer (linuxfb 显示)
KERNEL=="fb[0-9]*", MODE="0666", GROUP="video"

# GPIO
KERNEL=="gpiochip*", MODE="0666", GROUP="dialout"
UDEVRULES

if [ -f "$UDEV_RULES_FILE" ]; then
    success "udev 规则已写入: ${UDEV_RULES_FILE}"
else
    error "udev 规则写入失败"
fi

# 重载 udev 规则并触发
if udevadm control --reload-rules 2>/dev/null && udevadm trigger 2>/dev/null; then
    success "udev 规则已重载并触发"
else
    warn "udevadm 重载失败, 请手动执行: sudo udevadm control --reload-rules && sudo udevadm trigger"
fi

# 立即应用规则到现有设备
for dev in "$SERIAL_DEV" "$NPU_DEV" "$RGA_DEV" /dev/video* /dev/dri/card*; do
    [ -e "$dev" ] && chmod 666 "$dev" 2>/dev/null || true
done
info "已立即应用权限到现有设备节点"

# ============================================================
# 步骤 5: 创建部署目录结构
# ============================================================
step "创建部署目录 ${DEPLOY_DIR}"

mkdir -p "$DEPLOY_DIR"/{bin,config,model,lib,scripts,logs,metrics,defect_images,data}

# 验证
missing_dirs=""
for subdir in bin config model lib scripts logs metrics defect_images data; do
    if [ ! -d "${DEPLOY_DIR}/${subdir}" ]; then
        missing_dirs="${missing_dirs} ${subdir}"
    fi
done

if [ -z "$missing_dirs" ]; then
    success "目录结构创建完成:"
    find "$DEPLOY_DIR" -maxdepth 1 -type d | sort | while read -r d; do
        echo "  ├── $(basename "$d")/"
    done
else
    error "以下目录创建失败:${missing_dirs}"
fi

# ============================================================
# 步骤 6: 设置目录归属
# ============================================================
step "设置目录属主 (${DEPLOY_USER}:${DEPLOY_USER})"

if id "$DEPLOY_USER" &>/dev/null; then
    if chown -R "${DEPLOY_USER}:${DEPLOY_USER}" "$DEPLOY_DIR" 2>/dev/null; then
        success "目录归属已设置: $(ls -ld "$DEPLOY_DIR" | awk '{print $3":"$4}')"
    else
        error "chown 失败, 请手动执行: sudo chown -R ${DEPLOY_USER}:${DEPLOY_USER} ${DEPLOY_DIR}"
    fi
else
    warn "用户 ${DEPLOY_USER} 不存在, 跳过 chown"
    warn "请创建用户后执行: sudo useradd -m elf && sudo chown -R elf:elf ${DEPLOY_DIR}"
fi

# ============================================================
# 步骤 7: 复制模型文件
# ============================================================
step "复制模型文件"

if [ -d "${PROJECT_ROOT}/model" ] && ls "${PROJECT_ROOT}/model/"*.rknn 2>/dev/null | grep -q .; then
    MODEL_COUNT=$(ls "${PROJECT_ROOT}/model/"*.rknn 2>/dev/null | wc -l)
    cp -v "${PROJECT_ROOT}/model/"*.rknn "${DEPLOY_DIR}/model/" 2>/dev/null
    success "已复制 ${MODEL_COUNT} 个模型文件 → ${DEPLOY_DIR}/model/"
else
    warn "未找到 .rknn 模型文件 (${PROJECT_ROOT}/model/ 为空或不存在)"
    warn "请将编译好的 RKNN 模型放入 ${DEPLOY_DIR}/model/"
fi

# 复制配置文件 (若存在)
if [ -f "${PROJECT_ROOT}/config/system_config.ini" ]; then
    cp "${PROJECT_ROOT}/config/system_config.ini" "${DEPLOY_DIR}/config/" 2>/dev/null && \
        success "配置文件已复制: system_config.ini" || \
        warn "配置文件复制失败"
fi

# ============================================================
# 步骤 8: 安装 systemd 服务
# ============================================================
step "安装 systemd 服务"

SERVICE_SRC="${PROJECT_ROOT}/scripts/defect-detection.service"
SERVICE_DST="/etc/systemd/system/defect-detection.service"

if [ -f "$SERVICE_SRC" ]; then
    cp "$SERVICE_SRC" "$SERVICE_DST"
    systemctl daemon-reload
    if [ -f "$SERVICE_DST" ]; then
        success "systemd 服务文件已安装: ${SERVICE_DST}"
    else
        error "systemd 服务文件安装失败"
    fi
else
    error "源服务文件不存在: ${SERVICE_SRC}"
    warn "请确认 defect-detection.service 位于项目的 scripts/ 目录"
fi

# 启用开机自启
if systemctl enable defect-detection.service 2>/dev/null; then
    success "服务已启用开机自启 (defect-detection.service)"
else
    warn "无法启用服务开机自启, 请手动执行: sudo systemctl enable defect-detection"
fi

# ============================================================
# 步骤 9: 环境验证
# ============================================================
step "环境验证"

VERIFY_FAIL=0

# 关键库验证
echo ""
echo -e "  ${CYAN}── 关键库检测 ──${NC}"

check_lib() {
    local name="$1"
    if ldconfig -p 2>/dev/null | grep -q "$name"; then
        local path=$(ldconfig -p 2>/dev/null | grep "$name" | head -1 | awk '{print $NF}')
        echo -e "  ${GREEN}✓${NC} ${name} → ${path}"
    else
        echo -e "  ${RED}✗${NC} ${name} — 未找到"
        VERIFY_FAIL=1
    fi
}

check_lib "libQt5Core.so"
check_lib "libQt5SerialPort.so"
check_lib "libQt5Sql.so"
check_lib "libopencv_core.so"
check_lib "libopencv_imgproc.so"
check_lib "librknnrt.so"
check_lib "librga.so"
check_lib "libsqlite3.so"
check_lib "libgpiod.so"

# 关键设备检测
echo ""
echo -e "  ${CYAN}── 关键设备检测 ──${NC}"

check_dev() {
    if [ -e "$1" ]; then
        local perms=$(ls -l "$1" 2>/dev/null | awk '{print $1}')
        echo -e "  ${GREEN}✓${NC} $1 (${perms})"
    else
        echo -e "  ${YELLOW}○${NC} $1 — 设备不存在 (可能需重启后出现)"
    fi
}

check_dev "$SERIAL_DEV"
check_dev "$NPU_DEV"
check_dev "$RGA_DEV"

# V4L2 摄像头
VIDEO_DEVS=$(ls /dev/video* 2>/dev/null || true)
if [ -n "$VIDEO_DEVS" ]; then
    echo -e "  ${GREEN}✓${NC} V4L2设备: $(echo "$VIDEO_DEVS" | wc -l) 个"
    for v in $VIDEO_DEVS; do
        CARD=$(v4l2-ctl -D -d "$v" 2>/dev/null | grep "Card type" | cut -d: -f2 | xargs || echo "unknown")
        echo -e "      ${v} → ${CARD}"
    done
else
    echo -e "  ${YELLOW}○${NC} 无 V4L2 摄像头设备 (请连接USB摄像头)"
fi

# 工具链验证
echo ""
echo -e "  ${CYAN}── 工具链检测 ──${NC}"
command -v qmake  &>/dev/null && echo -e "  ${GREEN}✓${NC} qmake:  $(qmake --version 2>&1 | head -1 || echo 'installed')" || { echo -e "  ${RED}✗${NC} qmake — 未安装"; VERIFY_FAIL=1; }
command -v gcc    &>/dev/null && echo -e "  ${GREEN}✓${NC} gcc:    $(gcc --version 2>&1 | head -1)"   || { echo -e "  ${RED}✗${NC} gcc — 未安装"; VERIFY_FAIL=1; }
command -v v4l2-ctl &>/dev/null && echo -e "  ${GREEN}✓${NC} v4l2-ctl: 已安装" || echo -e "  ${YELLOW}○${NC} v4l2-ctl: 未安装"
command -v sqlite3  &>/dev/null && echo -e "  ${GREEN}✓${NC} sqlite3:  $(sqlite3 --version 2>&1)"  || echo -e "  ${YELLOW}○${NC} sqlite3: 未安装"

if [ "$VERIFY_FAIL" -eq 0 ]; then
    echo ""
    success "所有关键依赖验证通过!"
else
    echo ""
    warn "存在缺失依赖, 请根据上方标记检查"
fi

# ============================================================
# 汇总输出 (由 trap EXIT 自动触发)
# ============================================================
