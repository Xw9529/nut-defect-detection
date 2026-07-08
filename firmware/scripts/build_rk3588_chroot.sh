#!/bin/bash
# ============================================================
# build_rk3588_chroot.sh — [DEPRECATED] 旧 chroot 交叉编译脚本
# 适配硬件: PC x86_64 宿主机 chroot 交叉编译 (已废弃)
# 替代: 请在 RK3588 开发板上使用 build_local.sh
# 竞赛版本: DefectDetectionUI2 v2.0
# ============================================================
set -euo pipefail

PROJECT_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="$PROJECT_ROOT/build_rk3588"
DEPLOY_DIR="$PROJECT_ROOT/deploy"

RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
NC='\033[0m'

info()  { echo -e "${GREEN}[INFO]${NC}  $*"; }
warn()  { echo -e "${YELLOW}[WARN]${NC}  $*"; }
die()   { echo -e "${RED}[ERROR]${NC} $*"; exit 1; }

echo ""
echo "=========================================="
echo " DefectDetectionUI2 — RK3588 chroot 编译"
echo "=========================================="
echo ""

# === Step 1: 环境检查 ===
info "Step 1/8: 检查编译环境..."

# 确认在 ARM64 chroot 内
ARCH=$(uname -m)
if [ "$ARCH" != "aarch64" ]; then
    die "当前架构为 $ARCH，需要在 aarch64 chroot 内执行。请先进入 chroot 环境。"
fi
info "架构确认: $ARCH"

# 检查 qmake
QMAKE=$(command -v qmake 2>/dev/null || echo "")
if [ -z "$QMAKE" ]; then
    die "qmake 未找到，请安装: apt install qt5-qmake qtbase5-dev"
fi
info "qmake: $($QMAKE --version 2>&1 | head -1)"

# 检查 gcc
if ! command -v gcc &>/dev/null; then
    die "gcc 未找到，请安装: apt install build-essential"
fi
info "gcc:   $(gcc --version | head -1)"

# 检查 SDK（非强制）
[ -d /usr/include/rknn ] && info "RKNN SDK: 系统路径 /usr/include/rknn"  || warn "RKNN SDK 未安装（编译可能失败）"
[ -d /usr/include/rga  ] && info "RGA SDK:  系统路径 /usr/include/rga"   || warn "RGA SDK 未安装（编译可能失败）"
[ -f /usr/include/gpiod.h ] && info "libgpiod:  系统已安装"               || warn "libgpiod 未安装（GPIO功能不可用）"

# === Step 2: 清理旧产物 ===
info "Step 2/8: 清理旧编译产物..."
cd "$PROJECT_ROOT"
rm -rf "$BUILD_DIR"
# [FIX-P1] 补充完整的构建中间目录清理，覆盖 .pro 中所有 DESTDIR/OBJECTS_DIR/MOC_DIR/RCC_DIR/UI_DIR:
rm -rf bin/rk3588 obj/rk3588 moc/rk3588 rcc/rk3588 ui_gen/rk3588
# 同时清理可能残留的 Makefile 及 qmake 缓存:
rm -f  Makefile .qmake.stash
info "清理完成"

# === Step 3: 创建构建目录 ===
info "Step 3/8: 创建构建目录..."
mkdir -p "$BUILD_DIR" && cd "$BUILD_DIR"

# === Step 4: qmake ===
info "Step 4/8: 运行 qmake (CONFIG+=rk3588)..."
$QMAKE "CONFIG+=rk3588" ../DefectDetectionUI2.pro \
    || die "qmake 执行失败。请检查: Qt5 开发包是否正确安装？SDK 头文件路径是否正确？"
info "qmake 完成"

# === Step 5: make ===
info "Step 5/8: 并行编译 (make -j$(nproc))..."
make -j$(nproc) || die "编译失败，请根据上方错误信息修复后重试"

# 定位产物
BINARY=""
for candidate in \
    "$PROJECT_ROOT/bin/rk3588/DefectDetectionUI2" \
    "$BUILD_DIR/DefectDetectionUI2"; do
    [ -f "$candidate" ] && { BINARY="$candidate"; break; }
done
[ -z "$BINARY" ] && die "未找到编译产物，请检查 DESTDIR 设置"
info "编译成功: $BINARY"
file "$BINARY"

# === Step 6: 模型文件校验 ===
info "Step 6/8: 校验 RKNN 模型文件..."
MODEL_SRC="$PROJECT_ROOT/model/best_final_int8.rknn"
MODEL_FALLBACK="$PROJECT_ROOT/engine/best_final(1).rknn"
if [ -f "$MODEL_SRC" ]; then
    info "模型文件已就绪: $MODEL_SRC"
elif [ -f "$MODEL_FALLBACK" ]; then
    warn "model/best_final_int8.rknn 不存在，从 engine/ 自动复制..."
    cp "$MODEL_FALLBACK" "$MODEL_SRC"
    info "已复制: $MODEL_SRC"
else
    die "RKNN 模型文件缺失！请将 .rknn 模型放入 model/ 目录，"
    die "文件名需与 config/system_config.ini 中 [Model] Path 一致。"
    die "当前期望: model/best_final_int8.rknn"
fi

# === Step 7: 打包 deploy ===
info "Step 7/8: 打包部署目录..."
rm -rf "$DEPLOY_DIR"
# 【修复P1-11】全局统一 model/ 目录命名
mkdir -p "$DEPLOY_DIR"/{bin,model,config,lib,scripts,logs}

# 二进制
cp "$BINARY" "$DEPLOY_DIR/bin/"
strip "$DEPLOY_DIR/bin/DefectDetectionUI2" 2>/dev/null || true

# 模型 + 配置
[ -d "$PROJECT_ROOT/model" ] && cp -r "$PROJECT_ROOT/model/"* "$DEPLOY_DIR/model/" \
    || warn "model/ 目录不存在，请手动放置 .rknn 模型文件"
[ -d "$PROJECT_ROOT/config" ] && cp -r "$PROJECT_ROOT/config/"* "$DEPLOY_DIR/config/" \
    || warn "config/ 目录不存在"
# [FIX] 复制所有脚本（含 deploy/env_check/env_setup/log_rotate + 三套压力测试）
[ -d "$PROJECT_ROOT/scripts" ] && cp "$PROJECT_ROOT/scripts/"*.sh "$DEPLOY_DIR/scripts/" 2>/dev/null || true
[ -f "$PROJECT_ROOT/scripts/defect-detection.service" ] \
    && cp "$PROJECT_ROOT/scripts/defect-detection.service" "$DEPLOY_DIR/scripts/" \
    || warn "service 文件未找到"

# 收集运行时 .so 依赖（排除系统基础库）
info "收集运行时动态库..."
# [FIX] 原 while read ... | (pipe) 将循环放入 subshell，内部计数器 LIBS_COPIED
#       在 subshell 退出后丢失（始终为 0）。改用进程替换 < <() 避免 subshell。
NEEDED_LIBS=()
while IFS= read -r lib; do
    NEEDED_LIBS+=("$lib")
done < <(readelf -d "$BINARY" 2>/dev/null | grep NEEDED | awk '{print $NF}' | tr -d '[]')

for lib in "${NEEDED_LIBS[@]}"; do
    for search in "$PROJECT_ROOT/libs/rknn/lib" /usr/lib /usr/lib/aarch64-linux-gnu; do
        if [ -f "$search/$lib" ]; then
            cp "$search/$lib" "$DEPLOY_DIR/lib/" 2>/dev/null || true
            break
        fi
    done
done

# 关键 SDK 库（即使不在 NEEDED 中，运行时 dlopen 也需要）
[ -f /usr/lib/librknnrt.so   ] && cp /usr/lib/librknnrt.so   "$DEPLOY_DIR/lib/" 2>/dev/null || true
[ -f /usr/lib/librga.so      ] && cp /usr/lib/librga.so      "$DEPLOY_DIR/lib/" 2>/dev/null || true
[ -f /usr/lib/libgpiod.so.2  ] && cp /usr/lib/libgpiod.so.2  "$DEPLOY_DIR/lib/" 2>/dev/null || true

LIB_COUNT=$(ls "$DEPLOY_DIR/lib/" 2>/dev/null | wc -l)
info "已收集 $LIB_COUNT 个 .so 文件到 deploy/lib/"

# === Step 8: 生成启动脚本 + README ===
info "Step 8/8: 生成启动脚本和部署说明..."

cat > "$DEPLOY_DIR/start.sh" << 'STARTSCRIPT'
#!/bin/bash
# ============================================================
# DefectDetectionUI2 RK3588 启动脚本
# 功能: NPU驱动校验 → 显示平台适配 → 启动应用程序
# ============================================================
set -euo pipefail

DEPLOY_DIR="$(cd "$(dirname "$0")" && pwd)"
export LD_LIBRARY_PATH="${DEPLOY_DIR}/lib:${LD_LIBRARY_PATH}"

# ===== 优化2: 前置 NPU 驱动校验 =====
# RK3588 NPU基于DRM框架, 设备节点为 /dev/dri/renderD129
if [ ! -e /dev/dri/renderD129 ]; then
    echo "============================================"
    echo " [FATAL] NPU 驱动未加载！"
    echo "  设备 /dev/dri/renderD129 不存在，AI 推理不可用。"
    echo "  请执行: ls -la /dev/dri/renderD* && dmesg | grep -i rknpu"
    echo "  拒绝启动以防止空跑。"
    echo "============================================"
    exit 1
fi

# ===== 优化4: 显示平台双模式适配 =====
# 默认 linuxfb (Framebuffer 直写), 可通过环境变量切换 eglfs。
#   linuxfb: QT_QPA_PLATFORM=linuxfb:fb=/dev/fb0   (无GPU依赖, 低延迟)
#   eglfs:   QT_QPA_PLATFORM=eglfs                   (GPU合成, 需Mali驱动)
if [ "${QT_QPA_PLATFORM:-}" = "" ]; then
    if [ -e /dev/dri/card0 ] && lsmod 2>/dev/null | grep -qi mali; then
        export QT_QPA_PLATFORM="eglfs"
        echo "[START] 检测到 Mali GPU，使用 eglfs 显示后端"
    else
        export QT_QPA_PLATFORM="linuxfb:fb=/dev/fb0"
        echo "[START] 使用 linuxfb Framebuffer 显示后端"
    fi
else
    echo "[START] 使用环境变量指定的显示后端: ${QT_QPA_PLATFORM}"
fi

cd "${DEPLOY_DIR}"
exec "${DEPLOY_DIR}/bin/DefectDetectionUI2" "$@"
STARTSCRIPT
chmod +x "$DEPLOY_DIR/start.sh"

cat > "$DEPLOY_DIR/README.txt" << 'README'
===========================================
 DefectDetectionUI2 RK3588 部署包
===========================================

目录:
  bin/        可执行文件
  lib/        运行时动态库 (Qt, OpenCV, librknnrt, librga...)
  model/      RKNN 模型文件 (.rknn)
  config/     配置文件 (system_config.ini)
  scripts/    辅助脚本 + systemd 服务
  logs/       日志目录
  start.sh    一键启动脚本

板端部署:
  scp -r deploy/* root@<板端IP>:/opt/defect-detection/
  ssh root@<板端IP> "cd /opt/defect-detection && bash start.sh"

安装为系统服务（开机自启）:
  cp scripts/defect-detection.service /etc/systemd/system/
  systemctl daemon-reload
  systemctl enable defect-detection
  systemctl start defect-detection

查看日志:
  journalctl -u defect-detection -f
  tail -f /opt/defect-detection/logs/*.log

卸载:
  systemctl stop defect-detection
  systemctl disable defect-detection
  rm -rf /opt/defect-detection
===========================================
README

echo ""
echo "=========================================="
echo " chroot 编译完成！"
echo "=========================================="
echo " 产物  : $BINARY"
echo " 部署包: $DEPLOY_DIR"
echo " 大小  : $(du -sh "$DEPLOY_DIR" 2>/dev/null | cut -f1)"
echo ""
echo "部署到 RK3588 板端:"
echo "  scp -r $DEPLOY_DIR/* root@<板端IP>:/opt/defect-detection/"
echo "=========================================="
