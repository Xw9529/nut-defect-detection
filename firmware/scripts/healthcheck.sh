#!/bin/bash
# ============================================================
# healthcheck.sh — 健康自检脚本 (进程/内存/NPU/磁盘 5项)
# 适配硬件: RK3588 ARM64 开发板本地编译
# 用法: bash healthcheck.sh [--prom] [--strict] [--help]
#       --prom    Prometheus Textfile Collector 指标输出
#       --strict  任意检查失败 exit 1 (systemd ExecStartPost)
# 【修复P1-9】遍历所有位置参数，支持 --prom/--strict 任意顺序组合
# 竞赛版本: DefectDetectionUI2 v2.0
# ============================================================
set -euo pipefail

DEPLOY_DIR="${DEPLOY_DIR:-/opt/defect-detection}"
PROC_NAME="DefectDetectionUI2"
METRICS_DIR="${DEPLOY_DIR}/metrics"
LOG_FILE="${DEPLOY_DIR}/logs/healthcheck.log"
PROM_MODE=false
STRICT_MODE=false

# 【修复P1-9】循环遍历所有参数，支持任意顺序组合 --prom --strict
for arg in "$@"; do
    case "$arg" in
        --prom)   PROM_MODE=true ;;
        --strict) STRICT_MODE=true ;;
        --help)
            echo "用法: bash healthcheck.sh [--prom] [--strict] [--help]"
            echo "  --prom    输出 Prometheus Textfile Collector 指标文件"
            echo "  --strict  任意检查失败 exit 1（用于 systemd ExecStartPost）"
            echo "  --help    显示此帮助信息"
            exit 0
            ;;
    esac
done

RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
NC='\033[0m'

ok()   { $PROM_MODE || echo -e "  ${GREEN}[OK]${NC}   $*"; }
warn() { $PROM_MODE || echo -e "  ${YELLOW}[WARN]${NC} $*"; }
fail() { $PROM_MODE || echo -e "  ${RED}[FAIL]${NC}  $*"; }

# 计数器
PASS=0; WARN=0; FAIL_COUNT=0

# ===== 1. 进程存活 =====
PID=$(pidof "$PROC_NAME" 2>/dev/null || echo "")
if [ -z "$PID" ]; then
    fail "进程 $PROC_NAME 未运行"
    FAIL_COUNT=$((FAIL_COUNT + 1))
    PROC_ALIVE=0
else
    ok "进程 $PROC_NAME PID=$PID"
    PASS=$((PASS + 1))
    PROC_ALIVE=1
fi

# ===== 2. 内存基准 =====
MEM_OK=0
MEM_MB=0
if [ "$PROC_ALIVE" -eq 1 ]; then
    RSS_KB=$(ps -p "$PID" -o rss= 2>/dev/null || echo "0")
    MEM_MB=$((RSS_KB / 1024))
    if [ "$MEM_MB" -gt 768 ]; then
        fail "内存 RSS=${MEM_MB}MB 接近上限 (768MB)"
        FAIL_COUNT=$((FAIL_COUNT + 1))
    elif [ "$MEM_MB" -gt 600 ]; then
        warn "内存 RSS=${MEM_MB}MB 偏高 (>600MB)"
        WARN=$((WARN + 1))
        MEM_OK=1
    elif [ "$MEM_MB" -lt 15 ] && [ "$PROC_ALIVE" -eq 1 ]; then
        warn "内存 RSS=${MEM_MB}MB 异常偏低 — 可能为启动中状态"
        WARN=$((WARN + 1))
        MEM_OK=1
    else
        ok "内存 RSS=${MEM_MB}MB (正常范围 15-600MB)"
        PASS=$((PASS + 1))
        MEM_OK=1
    fi
fi

# ===== 3. 文件描述符泄漏检测 (P0) =====
FD_OK=0
FD_COUNT=0
if [ "$PROC_ALIVE" -eq 1 ]; then
    FD_COUNT=$(ls /proc/"$PID"/fd 2>/dev/null | wc -l || echo "0")
    if [ "$FD_COUNT" -gt 200 ]; then
        fail "文件描述符 FD=${FD_COUNT} 超过上限 (200) — 可能存在泄漏"
        FAIL_COUNT=$((FAIL_COUNT + 1))
    elif [ "$FD_COUNT" -gt 100 ]; then
        warn "文件描述符 FD=${FD_COUNT} 偏高 (>100)"
        WARN=$((WARN + 1))
        FD_OK=1
    else
        ok "文件描述符 FD=${FD_COUNT} (正常 <100)"
        PASS=$((PASS + 1))
        FD_OK=1
    fi
fi

# ===== 4. NPU 驱动状态 =====
# RK3588 原厂NPU驱动基于DRM框架，设备节点: /dev/dri/renderD129~D130
NPU_OK=0
if [ -e /dev/dri/renderD129 ]; then
    ok "NPU设备已就绪 (/dev/dri/renderD129)"
    PASS=$((PASS + 1))
    NPU_OK=1
else
    fail "NPU设备不存在 — AI推理不可用"
    FAIL_COUNT=$((FAIL_COUNT + 1))
fi

# ===== 5. 磁盘容量 =====
DISK_OK=0
IMG_DIR="${DEPLOY_DIR}/defect_images"
LOG_DIR_CHECK="${DEPLOY_DIR}/logs"

# 分区可用空间
AVAIL_KB=$(df "$DEPLOY_DIR" 2>/dev/null | awk 'NR>1{print $4}' || echo "0")
AVAIL_MB=$((AVAIL_KB / 1024))
if [ "$AVAIL_KB" -gt 102400 ]; then  # >100MB
    ok "磁盘可用: ${AVAIL_MB}MB (分区剩余)"
    PASS=$((PASS + 1))
    DISK_OK=1
else
    fail "磁盘可用仅 ${AVAIL_MB}MB (<100MB) — 存在写满风险"
    FAIL_COUNT=$((FAIL_COUNT + 1))
fi

# 缺陷截图目录
if [ -d "$IMG_DIR" ]; then
    IMG_SIZE_KB=$(du -sk "$IMG_DIR" 2>/dev/null | cut -f1 || echo "0")
    IMG_SIZE_MB=$((IMG_SIZE_KB / 1024))
    if [ "$IMG_SIZE_MB" -gt 800 ]; then
        warn "defect_images/ ${IMG_SIZE_MB}MB 超过 800MB 警戒线"
        WARN=$((WARN + 1))
    else
        ok "defect_images/ ${IMG_SIZE_MB}MB (上限 800MB)"
        PASS=$((PASS + 1))
    fi
fi

# ===== 6. RGA 加速器 =====
if [ -e /dev/rga ]; then
    ok "RGA设备 /dev/rga 存在"
    PASS=$((PASS + 1))
else
    warn "RGA设备 /dev/rga 不存在 — 图像处理将降级 CPU"
    WARN=$((WARN + 1))
fi

# ===== Prometheus 模式: 仅输出指标 =====
if $PROM_MODE; then
    mkdir -p "$METRICS_DIR"
    METRICS_FILE="${METRICS_DIR}/defect_detection.prom"
    cat > "${METRICS_FILE}.tmp" << METRICS
# HELP defect_process_alive 进程存活状态 (1=运行 0=未运行)
# TYPE defect_process_alive gauge
defect_process_alive ${PROC_ALIVE}
# HELP defect_process_rss_kb 进程 RSS 内存 (KB)
# TYPE defect_process_rss_kb gauge
defect_process_rss_kb ${RSS_KB:-0}
# HELP defect_process_fd_count 进程文件描述符数量
# TYPE defect_process_fd_count gauge
defect_process_fd_count ${FD_COUNT:-0}
# HELP defect_npu_available NPU 驱动可用 (1=可用 0=不可用)
# TYPE defect_npu_available gauge
defect_npu_available ${NPU_OK}
# HELP defect_disk_avail_kb 部署分区可用空间 (KB)
# TYPE defect_disk_avail_kb gauge
defect_disk_avail_kb ${AVAIL_KB:-0}
# HELP defect_images_size_kb 缺陷截图目录大小 (KB)
# TYPE defect_images_size_kb gauge
defect_images_size_kb ${IMG_SIZE_KB:-0}
# HELP defect_health_status 综合健康状态 (0=OK 1=WARN 2=FAIL)
# TYPE defect_health_status gauge
defect_health_status $([ $FAIL_COUNT -gt 0 ] && echo 2 || ([ $WARN -gt 0 ] && echo 1) || echo 0)
METRICS
    mv "${METRICS_FILE}.tmp" "$METRICS_FILE"
    echo "OK: Prometheus metrics written to $METRICS_FILE"
    exit 0
fi

# ===== 日志记录 =====

# [修复P2] 日志目录权限自愈 + 写入保护，防止 sudo 部署后 elf 用户无写权限
LOG_DIR_WRITE="$(dirname "$LOG_FILE")"
mkdir -p "$LOG_DIR_WRITE"
if [ ! -w "$LOG_DIR_WRITE" ]; then
    chmod 755 "$LOG_DIR_WRITE" 2>/dev/null || true
fi
{
    echo "[$(date '+%Y-%m-%d %H:%M:%S')] HealthCheck: PASS=$PASS WARN=$WARN FAIL=$FAIL_COUNT"
    echo "  Process: $( [ $PROC_ALIVE -eq 1 ] && echo "PID=$PID RSS=${MEM_MB}MB" || echo "DEAD" )"
    echo "  NPU:     $( [ $NPU_OK -eq 1 ] && echo "OK" || echo "MISSING" )"
    echo "  Disk:    avail=${AVAIL_MB}MB images=${IMG_SIZE_MB:-N/A}MB"
} >> "$LOG_FILE" 2>/dev/null || true

# ===== 汇总 =====
echo ""
echo "========== 健康检查: PASS=$PASS WARN=$WARN FAIL=$FAIL_COUNT =========="

if $STRICT_MODE; then
    if [ $FAIL_COUNT -gt 0 ]; then
        exit 1
    fi
fi

if [ $FAIL_COUNT -gt 0 ]; then
    echo "⚠️ 存在 FAIL 项，请检查日志: $LOG_FILE"
    exit 1
fi
echo "✅ 系统健康检查通过"
exit 0
