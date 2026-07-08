#!/bin/bash
# ============================================================
# chroot_install_qt_deps.sh — [DEPRECATED] 旧 chroot Qt5 依赖安装
# 适配硬件: chroot ARM64 环境 (已废弃)
# 替代: 在 RK3588 开发板上直接 apt install qt5-qmake qtbase5-dev ...
# 竞赛版本: DefectDetectionUI2 v2.0
# ============================================================
set -euo pipefail
# 用法: sudo bash chroot_install_qt_deps.sh
# ============================================================

RED='\033[0;31m'
GREEN='\033[0;32m'
NC='\033[0m'
info()  { echo -e "${GREEN}[OK]${NC}  $*"; }
die()   { echo -e "${RED}[FAIL]${NC} $*"; exit 1; }

echo "=========================================="
echo " RK3588 chroot Qt5 编译依赖安装"
echo "=========================================="

# 必须 root
[ "$(id -u)" -eq 0 ] || die "请使用 sudo 运行此脚本"

# === Step 1: DNS ===
echo "[1/5] 配置 DNS..."
cat > /etc/resolv.conf << 'DNS' 2>/dev/null || true
nameserver 8.8.8.8
nameserver 114.114.114.114
DNS
info "DNS 已配置"

# === Step 2: apt update ===
echo "[2/5] 更新软件源..."
apt-get update -y || die "apt update 失败，请检查网络连接"
info "软件源已更新"

# === Step 3: 核心编译工具链 ===
echo "[3/5] 安装核心编译工具链..."
apt-get install -y \
    build-essential \
    gcc g++ \
    make \
    pkg-config \
    || die "核心工具链安装失败"
info "gcc/g++/make 已安装"

# === Step 4: Qt5 全套开发包 ===
echo "[4/5] 安装 Qt5 开发包..."
apt-get install -y \
    qt5-qmake \
    qtbase5-dev \
    libqt5sql5-sqlite \
    libqt5multimedia5-dev \
    libqt5multimediawidgets5 \
    || die "Qt5 开发包安装失败，请检查 apt 源是否包含 ARM64 ports"
info "Qt5 开发包已安装"

# === Step 5: OpenCV + 硬件加速库 ===
echo "[5/5] 安装 OpenCV 和硬件 SDK..."
apt-get install -y \
    libopencv-dev \
    libopencv-core-dev \
    libopencv-imgproc-dev \
    libopencv-highgui-dev \
    libopencv-videoio-dev \
    libgpiod-dev \
    || die "OpenCV / libgpiod 安装失败"
info "OpenCV + libgpiod 已安装"

echo ""
echo "=========================================="
echo " 安装完成！"
echo "=========================================="
echo ""
echo "验证安装:"
echo "  qmake --version:       $(qmake --version 2>&1 | head -1 || echo 'NOT FOUND')"
echo "  gcc --version:         $(gcc --version 2>&1 | head -1 || echo 'NOT FOUND')"
echo "  opencv version:        $(pkg-config --modversion opencv4 2>/dev/null || echo 'NOT FOUND')"
echo "  libgpiod:              $(dpkg -l libgpiod-dev 2>/dev/null | grep libgpiod || echo 'NOT FOUND')"
echo ""
echo "RKNN / RGA SDK 需手动安装 (从 Rockchip 官方获取):"
echo "  1. 下载 RKNN Toolkit 2 SDK (librknnrt.so + rknn_api.h)"
echo "  2. 下载 librga (librga.so + rga/ + im2d.h)"
echo "  3. 放置到 /usr/lib/ 和 /usr/include/ 或通过环境变量指定路径"
echo ""
echo "现在可以执行: qmake CONFIG+=rk3588 && make -j\$(nproc)"
