#!/bin/bash
# ============================================================
# disk_growth_check.sh — 24h 磁盘增长检查 (KB精度)
# 适配硬件: RK3588 ARM64 开发板本地编译
# 用法: bash scripts/disk_growth_check.sh
# 验收标准: 24h增长<1GB, defect_images/≤800MB, logs/≤100MB自动清理
# 竞赛版本: DefectDetectionUI2 v2.0
# ============================================================
set -euo pipefail

PROJECT_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
LOG_DIR="$PROJECT_ROOT/logs"
IMG_DIR="$PROJECT_ROOT/defect_images"
CRASH_DIR="$PROJECT_ROOT"              # crash_dump_*.log

RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
NC='\033[0m'

info()  { echo -e "${GREEN}[INFO]${NC}  $*"; }
warn()  { echo -e "${YELLOW}[WARN]${NC}  $*"; }
error() { echo -e "${RED}[ERROR]${NC} $*"; }

echo ""
echo "=========================================="
echo " DefectDetectionUI2 磁盘增长检查"
echo "=========================================="
echo ""

# [FIX] 校验 crontab log_rotate 是否已配置
info "检查 crontab 日志轮转配置..."
if crontab -l 2>/dev/null | grep -q "log_rotate"; then
    info "log_rotate crontab 已配置"
else
    warn "log_rotate crontab 未配置！磁盘增长可能失控"
    warn "执行: echo '0 2 * * * ${PROJECT_ROOT}/scripts/log_rotate.sh ${LOG_DIR}' | crontab -"
fi

# [补充] 日志目录即时容量检查: 超过 100MB 立即触发 log_rotate
if [ -d "$LOG_DIR" ]; then
    LOG_SIZE_KB=$(du -sk "$LOG_DIR" 2>/dev/null | cut -f1 || echo "0")
    LOG_SIZE_MB=$((LOG_SIZE_KB / 1024))
    if [ "$LOG_SIZE_MB" -gt 100 ]; then
        warn "日志目录 ${LOG_SIZE_MB}MB > 100MB，立即执行 log_rotate 清理..."
        if [ -f "$PROJECT_ROOT/scripts/log_rotate.sh" ]; then
            bash "$PROJECT_ROOT/scripts/log_rotate.sh" "$LOG_DIR"
            info "log_rotate 已执行"
        else
            warn "log_rotate.sh 未找到，跳过"
        fi
    else
        info "日志目录: ${LOG_SIZE_MB}MB (正常, ≤100MB)"
    fi
fi
echo ""

# ----- 快照1: 当前状态 -----
# [FIX] du -sm 四舍五入到 MB，小增量被抹平。改用 du -sk (KB)，显示时 /1024 转 MB。
snapshot1() {
    S1_IMG_SIZE_KB=$(du -sk "$IMG_DIR" 2>/dev/null | cut -f1 || echo "0")
    S1_LOG_SIZE_KB=$(du -sk "$LOG_DIR" 2>/dev/null | cut -f1 || echo "0")
    S1_IMG_SIZE_MB=$((S1_IMG_SIZE_KB / 1024))
    S1_LOG_SIZE_MB=$((S1_LOG_SIZE_KB / 1024))
    S1_CRASH_COUNT=$(find "$CRASH_DIR" -maxdepth 1 -name "crash_dump_*" -type f 2>/dev/null | wc -l || echo "0")
    S1_IMG_COUNT=$(find "$IMG_DIR" -name "*.jpg" -type f 2>/dev/null | wc -l || echo "0")
    S1_LOG_COUNT=$(find "$LOG_DIR" -name "*.log" -type f 2>/dev/null | wc -l || echo "0")

    echo "--- 快照1 (当前) ---"
    echo "  defect_images/: ${S1_IMG_SIZE_MB}MB (${S1_IMG_COUNT} 个文件)"
    echo "  logs/:          ${S1_LOG_SIZE_MB}MB (${S1_LOG_COUNT} 个文件)"
    echo "  crash dumps:    ${S1_CRASH_COUNT} 个"
    echo ""
}

snapshot1

# ----- 等待24h -----
info "等待 24 小时后采集快照2..."
info "开始时间: $(date '+%Y-%m-%d %H:%M:%S')"
echo ""

# [FIX] 每小时打印一次心跳, 使用 du -sk (KB) 精度
for h in $(seq 1 24); do
    sleep 3600
    REMAIN=$((24 - h))
    IMG_NOW_KB=$(du -sk "$IMG_DIR" 2>/dev/null | cut -f1 || echo "0")
    LOG_NOW_KB=$(du -sk "$LOG_DIR" 2>/dev/null | cut -f1 || echo "0")
    IMG_NOW_MB=$((IMG_NOW_KB / 1024))
    LOG_NOW_MB=$((LOG_NOW_KB / 1024))
    info "[${h}/24h] defect_images=${IMG_NOW_MB}MB logs=${LOG_NOW_MB}MB (剩余 ${REMAIN}h)"
done

echo ""
echo "=========================================="
echo ""

# ----- 快照2: 24h后 -----
snapshot2() {
    S2_IMG_SIZE_KB=$(du -sk "$IMG_DIR" 2>/dev/null | cut -f1 || echo "0")
    S2_LOG_SIZE_KB=$(du -sk "$LOG_DIR" 2>/dev/null | cut -f1 || echo "0")
    S2_IMG_SIZE_MB=$((S2_IMG_SIZE_KB / 1024))
    S2_LOG_SIZE_MB=$((S2_LOG_SIZE_KB / 1024))
    S2_CRASH_COUNT=$(find "$CRASH_DIR" -maxdepth 1 -name "crash_dump_*" -type f 2>/dev/null | wc -l || echo "0")
    S2_IMG_COUNT=$(find "$IMG_DIR" -name "*.jpg" -type f 2>/dev/null | wc -l || echo "0")
    S2_LOG_COUNT=$(find "$LOG_DIR" -name "*.log" -type f 2>/dev/null | wc -l || echo "0")

    echo "--- 快照2 (24h后) ---"
    echo "  defect_images/: ${S2_IMG_SIZE_MB}MB (${S2_IMG_COUNT} 个文件)"
    echo "  logs/:          ${S2_LOG_SIZE_MB}MB (${S2_LOG_COUNT} 个文件)"
    echo "  crash dumps:    ${S2_CRASH_COUNT} 个"
    echo ""
}

snapshot2

# ----- 对比计算 -----
# [FIX] 使用 KB 精度计算增量，再转为 MB 显示
DELTA_IMG_KB=$((S2_IMG_SIZE_KB - S1_IMG_SIZE_KB))
DELTA_LOG_KB=$((S2_LOG_SIZE_KB - S1_LOG_SIZE_KB))
DELTA_CRASH=$((S2_CRASH_COUNT - S1_CRASH_COUNT))
DELTA_IMG_MB=$((DELTA_IMG_KB / 1024))
DELTA_LOG_MB=$((DELTA_LOG_KB / 1024))
TOTAL_GROWTH_MB=$((DELTA_IMG_MB + DELTA_LOG_MB))

echo "--- 24h 增长量 ---"
echo "  defect_images/: ${DELTA_IMG_MB}MB (精确: ${DELTA_IMG_KB}KB)"
echo "  logs/:          ${DELTA_LOG_MB}MB (精确: ${DELTA_LOG_KB}KB)"
echo "  crash dumps:    ${DELTA_CRASH} 个新增"
echo "  总增长:         ${TOTAL_GROWTH_MB}MB"
echo ""

# ----- 验收判定 -----
MAX_GROWTH_MB=1024  # 1GB
PASS=true

if [ "$TOTAL_GROWTH_MB" -gt "$MAX_GROWTH_MB" ]; then
    echo " ❌ 24h 磁盘增长 ${TOTAL_GROWTH_MB}MB > ${MAX_GROWTH_MB}MB (1GB) — 不合格"
    PASS=false
else
    echo " ✅ 24h磁盘增长: ${TOTAL_GROWTH_MB}MB ≤ ${MAX_GROWTH_MB}MB (1GB)"
fi

if [ "$S2_IMG_SIZE_MB" -gt 800 ]; then
    echo " ❌ defect_images/ 目录 ${S2_IMG_SIZE_MB}MB 超过 800MB 上限 — 自动清理可能未生效"
    PASS=false
else
    echo " ✅ defect_images/ 目录 ${S2_IMG_SIZE_MB}MB ≤ 800MB 上限"
fi

if [ "$DELTA_CRASH" -gt 0 ]; then
    echo " ⚠️  新增 ${DELTA_CRASH} 个 crash dump — 请检查日志"
fi

echo ""
if $PASS; then
    echo "=========================================="
    echo " ✅ 磁盘增长验收通过"
    echo "    24h 增长 ${TOTAL_GROWTH}MB (标准 <1GB)"
    echo "    自动清理机制生效"
    echo "=========================================="
else
    echo "=========================================="
    echo " ❌ 磁盘增长验收未通过"
    echo "    请检查 log_rotate crontab 和 defect_images 清理逻辑"
    echo "=========================================="
    exit 1
fi
