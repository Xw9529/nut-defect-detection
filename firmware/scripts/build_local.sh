#!/bin/bash
# ============================================================
# build_local.sh — RK3588 开发板本地一键编译
# 适配硬件: RK3588 ARM64 开发板本地编译
# 用法: bash scripts/build_local.sh [--clean]
#       --clean  先全量清理旧缓存再编译 (验收推荐)
# 竞赛版本: DefectDetectionUI2 v2.0
# ============================================================
set -euo pipefail

PROJECT_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="$PROJECT_ROOT/build_rk3588"
CLEAN_FIRST=false
[[ "${1:-}" == "--clean" ]] && CLEAN_FIRST=true

RED='\033[0;31m'; GREEN='\033[0;32m'; YELLOW='\033[1;33m'; NC='\033[0m'
info() { echo -e "${GREEN}[INFO]${NC}  $*"; }
warn() { echo -e "${YELLOW}[WARN]${NC} $*"; }
die()  { echo -e "${RED}[FATAL]${NC} $*"; exit 1; }

# [优化1] sudo 环境兼容: 检测到 sudo 但未使用 -E 时给出提示
if [ -n "${SUDO_USER:-}" ] && [ "${SUDO_USER}" != "root" ]; then
    warn "检测到通过 sudo 执行，请使用 sudo -E 保留用户环境变量"
    warn "正确用法: sudo -E bash scripts/build_local.sh [--clean]"
    warn "继续执行，但如果 QT/RKNN 环境变量缺失可能编译失败..."
fi

$CLEAN_FIRST && info "[--clean] 模式: 将先全量清理再编译"

echo ""
echo "=========================================="
echo " DefectDetectionUI2 — 本地一键编译"
$CLEAN_FIRST && echo " 模式: --clean (纯净编译)"
echo "=========================================="
echo ""

# ===== 环境检测 =====
info "[1/4] 检查编译环境..."
ARCH=$(uname -m)
# 修复P1-11：非aarch64架构(如x86_64)自动开启Mock模式编译，消除README与脚本的矛盾
if [ "$ARCH" != "aarch64" ]; then
    warn "当前架构为 $ARCH (非ARM64)，自动使用 Mock 模式编译 (CONFIG+=mock)"
    warn "Mock模式: 模拟推理引擎，不依赖RKNN/RGA，用于x86开发调试"
    USE_MOCK=true
else
    USE_MOCK=false
fi
command -v qmake  &>/dev/null || die "qmake 未安装: sudo apt install qt5-qmake qtbase5-dev"
command -v gcc    &>/dev/null || die "gcc 未安装: sudo apt install build-essential"
info "环境就绪: ARCH=$ARCH gcc=$(gcc --version | head -1 | awk '{print $NF}') mock=${USE_MOCK}"

# ===== 清理 =====
if $CLEAN_FIRST; then
    info "[2/4] --clean: 全量清理旧构建缓存..."
    cd "$PROJECT_ROOT"
    rm -rf "$BUILD_DIR" bin/rk3588 obj/rk3588 moc/rk3588 rcc/rk3588 ui_gen/rk3588
    rm -f Makefile .qmake.stash *.o *.moc
    # 清理可能散落的中间文件
    find . -name "*.o"   -delete 2>/dev/null || true
    find . -name "moc_*" -delete 2>/dev/null || true
    info "全量清理完成"
else
    info "[2/4] 增量清理..."
    cd "$PROJECT_ROOT"
    rm -rf "$BUILD_DIR" bin/rk3588 obj/rk3588 moc/rk3588 rcc/rk3588 ui_gen/rk3588
    rm -f Makefile .qmake.stash
    info "清理完成"
fi

# ===== qmake =====
info "[3/4] 生成 Makefile..."
mkdir -p "$BUILD_DIR" && cd "$BUILD_DIR"
# 修复P1-11：x86 Mock模式使用CONFIG+=mock，ARM真机使用CONFIG+=rk3588
if $USE_MOCK; then
    qmake CONFIG+=mock ../DefectDetectionUI2.pro || die "qmake (Mock模式) 失败"
else
    qmake CONFIG+=rk3588 ../DefectDetectionUI2.pro || die "qmake 失败"
fi

# ===== make =====
info "[4/4] 编译 (make -j$(nproc))..."
make -j$(nproc) 2>&1 | tee "$PROJECT_ROOT/build.log"

# 检查是否有 error
if grep -qE "^.*error:" "$PROJECT_ROOT/build.log" 2>/dev/null; then
    die "编译存在 error, 请查看 build.log"
fi

WARNINGS=$(grep -c "warning:" "$PROJECT_ROOT/build.log" 2>/dev/null || echo "0")
BINARY="$PROJECT_ROOT/bin/rk3588/DefectDetectionUI2"
[ -f "$BINARY" ] || BINARY="$BUILD_DIR/DefectDetectionUI2"
[ -f "$BINARY" ] || die "未找到编译产物"

echo ""
echo "=========================================="
echo " ✅ 编译成功"
echo "=========================================="
echo " 产物:    $BINARY"
echo " 警告数:  $WARNINGS"
echo " 架构:    $(file "$BINARY" | cut -d: -f2)"
echo "=========================================="
