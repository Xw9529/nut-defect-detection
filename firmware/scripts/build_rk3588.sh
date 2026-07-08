#!/bin/bash
# ============================================================
# build_rk3588.sh — [DEPRECATED] 旧交叉编译脚本 (PC→RK3588)
# 适配硬件: PC x86_64 宿主机交叉编译 (已废弃)
# 替代: 请在 RK3588 开发板上使用 build_local.sh
# 竞赛版本: DefectDetectionUI2 v2.0
# ============================================================
set -euo pipefail

PROJECT_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="$PROJECT_ROOT/build_rk3588"
DEPLOY_DIR="$PROJECT_ROOT/deploy"

# 交叉编译工具链前缀（可按需修改）
CROSS_PREFIX="${CROSS_PREFIX:-aarch64-linux-gnu-}"

# RKNN / RGA SDK 路径（可环境变量覆盖）
RKNN_SDK_PATH="${RKNN_SDK_PATH:-/opt/rknn-toolkit2/rknn_runtime/Linux/aarch64}"
RGA_SDK_PATH="${RGA_SDK_PATH:-/opt/rga/Linux/aarch64}"

# Qt aarch64 版本的 qmake（可环境变量覆盖）
QMAKE="${QMAKE:-${CROSS_PREFIX}qmake}"

RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
NC='\033[0m' # No Color

info()  { echo -e "${GREEN}[INFO]${NC}  $*"; }
warn()  { echo -e "${YELLOW}[WARN]${NC}  $*"; }
error() { echo -e "${RED}[ERROR]${NC} $*"; exit 1; }

echo ""
echo "=========================================="
echo " DefectDetectionUI2 — RK3588 交叉编译"
echo " 编译器 : ${CROSS_PREFIX}gcc/g++"
echo " qmake  : ${QMAKE}"
echo " RKNN   : ${RKNN_SDK_PATH}"
echo " RGA    : ${RGA_SDK_PATH}"
echo "=========================================="
echo ""

# ====== Step 1: 检查交叉编译工具链 ======
info "Step 1/8: 检查交叉编译工具链..."
if ! command -v ${CROSS_PREFIX}gcc &>/dev/null; then
    error "交叉编译器 ${CROSS_PREFIX}gcc 未找到，请先安装: apt install gcc-aarch64-linux-gnu g++-aarch64-linux-gnu"
fi
if ! command -v $QMAKE &>/dev/null; then
    error "qmake ($QMAKE) 未找到，请设置 QMAKE 环境变量指向 Qt aarch64 版本的 qmake"
fi
echo "  编译器: $(${CROSS_PREFIX}gcc --version | head -1)"
echo "  qmake : $(command -v $QMAKE)"

# ====== Step 2: 检查 SDK ======
info "Step 2/8: 检查 SDK 依赖..."
if [ ! -d "$RKNN_SDK_PATH/include" ]; then
    warn "RKNN SDK 未在 $RKNN_SDK_PATH 找到（将使用默认路径）"
    warn "请设置: export RKNN_SDK_PATH=/your/rknn/path"
fi
if [ ! -d "$RGA_SDK_PATH/include" ]; then
    warn "RGA SDK 未在 $RGA_SDK_PATH 找到（将使用默认路径）"
fi

# ====== Step 3: 清理旧产物 ======
info "Step 3/8: 清理编译产物..."
cd "$PROJECT_ROOT"
rm -rf "$BUILD_DIR"
# 清理 x86 产物（不影响 ARM 编译，但防止混淆）
make clean -s 2>/dev/null || true
rm -rf bin obj moc rcc

# ====== Step 4: 创建构建目录 ======
info "Step 4/8: 创建构建目录..."
mkdir -p "$BUILD_DIR" && cd "$BUILD_DIR"

# ====== Step 5: qmake ======
info "Step 5/8: 运行 qmake (CONFIG+=rk3588)..."
export RKNN_SDK_PATH
export RGA_SDK_PATH

# qmake 指定交叉编译器 + rk3588 平台配置
$QMAKE \
    "CONFIG+=rk3588" \
    "QMAKE_CC=${CROSS_PREFIX}gcc" \
    "QMAKE_CXX=${CROSS_PREFIX}g++" \
    "QMAKE_LINK=${CROSS_PREFIX}g++" \
    "QMAKE_AR=${CROSS_PREFIX}ar cqs" \
    "QMAKE_OBJCOPY=${CROSS_PREFIX}objcopy" \
    "QMAKE_STRIP=${CROSS_PREFIX}strip" \
    ../DefectDetectionUI2.pro \
    || error "qmake 执行失败，请检查 Qt aarch64 安装是否正确"

info "qmake 完成，Makefile 已生成"

# ====== Step 6: make ======
info "Step 6/8: 并行编译 (make -j$(nproc))..."
make -j$(nproc) || error "编译失败，请检查错误信息"

# 验证产物
BINARY="$BUILD_DIR/DefectDetectionUI2"
if [ ! -f "$BINARY" ] && [ -f "$PROJECT_ROOT/bin_rk3588/DefectDetectionUI2" ]; then
    BINARY="$PROJECT_ROOT/bin_rk3588/DefectDetectionUI2"
fi
if [ ! -f "$BINARY" ]; then
    error "未找到编译产物，请检查 DESTDIR 路径"
fi

info "编译成功: $BINARY"
file "$BINARY"

# ====== Step 7: 打包 deploy 目录 ======
info "Step 7/8: 打包部署目录..."
rm -rf "$DEPLOY_DIR"
mkdir -p "$DEPLOY_DIR"/{bin,models,config,lib,scripts,logs}

# 复制可执行文件
cp "$BINARY" "$DEPLOY_DIR/bin/"
${CROSS_PREFIX}strip "$DEPLOY_DIR/bin/DefectDetectionUI2" 2>/dev/null || true

# 复制模型和配置
# 【修复P1-11】全局统一 model/ 目录命名
cp -r "$PROJECT_ROOT/model/"*   "$DEPLOY_DIR/model/"   2>/dev/null || warn "model/ 目录为空"
cp -r "$PROJECT_ROOT/config/"*   "$DEPLOY_DIR/config/"   2>/dev/null || warn "config/ 目录为空"

# 复制脚本
cp "$PROJECT_ROOT/scripts/env_setup.sh"      "$DEPLOY_DIR/scripts/" 2>/dev/null || true
cp "$PROJECT_ROOT/scripts/log_rotate.sh"     "$DEPLOY_DIR/scripts/" 2>/dev/null || true
cp "$PROJECT_ROOT/scripts/env_check.sh"      "$DEPLOY_DIR/scripts/" 2>/dev/null || true
cp "$PROJECT_ROOT/scripts/defect-detection.service" "$DEPLOY_DIR/scripts/" 2>/dev/null || true

# 收集运行时依赖库
info "收集运行时依赖库..."
TMP_LDD=$(mktemp)
${CROSS_PREFIX}readelf -d "$BINARY" 2>/dev/null | grep NEEDED | awk '{print $NF}' | tr -d '[]' > "$TMP_LDD" || true
LIB_COUNT=0
while IFS= read -r lib; do
    # 在交叉编译 sysroot 中搜索
    SYSROOT="${SYSROOT:-/usr/aarch64-linux-gnu}"
    FOUND=$(find "$SYSROOT" /opt -name "$lib" -type f 2>/dev/null | head -1)
    if [ -n "$FOUND" ]; then
        cp "$FOUND" "$DEPLOY_DIR/lib/" 2>/dev/null && LIB_COUNT=$((LIB_COUNT + 1)) || true
    fi
done < "$TMP_LDD"
rm -f "$TMP_LDD"
info "已收集 $LIB_COUNT 个依赖库到 deploy/lib/"

# 确保 RKNN Runtime 库也被复制
if [ -f "$RKNN_SDK_PATH/lib/librknnrt.so" ]; then
    cp "$RKNN_SDK_PATH/lib/librknnrt.so" "$DEPLOY_DIR/lib/" 2>/dev/null || true
fi
if [ -f "$RGA_SDK_PATH/lib/librga.so" ]; then
    cp "$RGA_SDK_PATH/lib/librga.so" "$DEPLOY_DIR/lib/" 2>/dev/null || true
fi

# ====== Step 8: 生成启动脚本 ======
info "Step 8/8: 生成启动脚本..."
cat > "$DEPLOY_DIR/start.sh" << 'STARTSCRIPT'
#!/bin/bash
# DefectDetectionUI2 — 启动脚本
DEPLOY_DIR="$(cd "$(dirname "$0")" && pwd)"
export LD_LIBRARY_PATH="${DEPLOY_DIR}/lib:${LD_LIBRARY_PATH}"
export QT_QPA_PLATFORM=linuxfb:fb=/dev/fb0
cd "${DEPLOY_DIR}"
exec "${DEPLOY_DIR}/bin/DefectDetectionUI2" "$@"
STARTSCRIPT
chmod +x "$DEPLOY_DIR/start.sh"

cat > "$DEPLOY_DIR/DEPLOY_README.txt" << 'README'
====================================================
 DefectDetectionUI2 — RK3588 部署包
====================================================

目录结构:
  bin/        — 可执行文件 DefectDetectionUI2
  lib/        — 运行时依赖的动态库 (Qt, OpenCV, RKNN, RGA)
  model/     — RKNN 模型文件
  config/     — 系统配置文件 (system_config.ini)
  scripts/    — 部署与服务脚本
  logs/       — 日志目录
  start.sh    — 一键启动脚本

部署步骤:
  1. 上传到开发板:
     scp -r deploy/* root@<板端IP>:/opt/defect-detection/
  2. SSH 登录后安装服务:
     cd /opt/defect-detection
     bash scripts/env_setup.sh
     cp scripts/defect-detection.service /etc/systemd/system/
     systemctl daemon-reload
     systemctl enable defect-detection
     systemctl start defect-detection
  3. 查看日志:
     journalctl -u defect-detection -f

手动启动:
  cd /opt/defect-detection && bash start.sh
====================================================
README

echo ""
echo "=========================================="
echo " 交叉编译完成！"
echo "=========================================="
echo " 产物   : $BINARY"
echo " 部署包 : $DEPLOY_DIR"
echo " 大小   : $(du -sh "$DEPLOY_DIR" 2>/dev/null | cut -f1)"
echo ""
echo "部署到板端:"
echo "  scp -r $DEPLOY_DIR/* root@<板端IP>:/opt/defect-detection/"
echo "=========================================="
