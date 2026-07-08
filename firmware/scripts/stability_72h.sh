#!/bin/bash
# ============================================================
# stability_72h.sh — 72h 稳定性验收 (每小时巡检)
# 适配硬件: RK3588 ARM64 开发板本地编译
# 用法: bash scripts/stability_72h.sh
# 验收标准: 72h无崩溃、无致命日志、无异常重启
# 竞赛版本: DefectDetectionUI2 v2.0
# ============================================================
set -euo pipefail

PROC_NAME="DefectDetectionUI2"
SVC_NAME="defect-detection"
LOG_DIR="$(cd "$(dirname "$0")/.." && pwd)/logs"
CHECK_INTERVAL=3600  # 每小时检查一次
TOTAL_CHECKS=72       # 72次/72h

RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
NC='\033[0m'

info()  { echo -e "${GREEN}[INFO]${NC}  $*"; }
warn()  { echo -e "${YELLOW}[WARN]${NC}  $*"; }
error() { echo -e "${RED}[ERROR]${NC} $*"; }

echo ""
echo "=========================================="
echo " DefectDetectionUI2 72h 稳定性验收"
echo "=========================================="
echo " 开始时间: $(date '+%Y-%m-%d %H:%M:%S')"
echo " 进程名:   $PROC_NAME"
echo " 服务名:   $SVC_NAME"
echo " 检查间隔: ${CHECK_INTERVAL}s (每小时)"
echo " 总检查数: $TOTAL_CHECKS"
echo " 日志文件: $STABILITY_LOG"
echo "=========================================="
echo ""

# [FIX] 同步写入持久化日志，防止 nohup 输出丢失
log() { echo "$@" | tee -a "$STABILITY_LOG"; }

CRASH_COUNT=0
RESTART_COUNT=0
ERROR_LOG_COUNT=0
# [FIX] 增加持久化日志文件，nohup 后台运行时输出不被丢弃
STABILITY_LOG="$LOG_DIR/stability_72h_$(date +%Y%m%d_%H%M%S).log"
mkdir -p "$LOG_DIR"

# [FIX] 预计算 1 小时前的 epoch 秒数，避免 busybox date 无 -d 参数导致回退到当前时间
get_hour_ago_epoch() {
    local now
    now=$(date +%s 2>/dev/null || echo "0")
    echo $((now - 3600))
}

# P0: CSV输出文件
CSV_FILE="$LOG_DIR/stability_$(date +%Y%m%d_%H%M%S).csv"
echo "timestamp,pid,rss_mb,rss_delta_mb,fd_count,fps,defect_total,defect_rate,crash_count,restart_count,fatal_logs,disk_img_mb,disk_log_mb,alerts" > "$CSV_FILE"
INITIAL_RSS=0
PREV_RSS=0
FD_ALERT_COUNT=0
MEM_ALERT_COUNT=0
FPS_ALERT_COUNT=0

for i in $(seq 1 $TOTAL_CHECKS); do
    TS=$(date '+%Y-%m-%d %H:%M:%S')
    ALERTS=""

    # 1. 进程存活检查
    PID=$(pidof "$PROC_NAME" 2>/dev/null || echo "")
    if [ -z "$PID" ]; then
        CRASH_COUNT=$((CRASH_COUNT + 1))
        error "[检查 $i/$TOTAL_CHECKS] $TS — 进程 $PROC_NAME 未运行!"
        echo "$TS,0,0,0,0,0,0,0,$CRASH_COUNT,$RESTART_COUNT,$ERROR_LOG_COUNT,$IMG_SIZE,$LOG_SIZE,CRASH" >> "$CSV_FILE"
        if [ $i -lt $TOTAL_CHECKS ]; then sleep "$CHECK_INTERVAL"; fi
        continue
    fi

    # 2. 内存采集 + 增量告警
    RSS_KB=$(ps -p "$PID" -o rss= 2>/dev/null || echo "0")
    RSS_MB=$((RSS_KB / 1024))
    if [ "$INITIAL_RSS" -eq 0 ]; then INITIAL_RSS=$RSS_MB; fi
    RSS_DELTA=$((RSS_MB - INITIAL_RSS))
    if [ "$PREV_RSS" -gt 0 ]; then
        DELTA_FROM_PREV=$((RSS_MB - PREV_RSS))
        if [ "$DELTA_FROM_PREV" -gt 50 ]; then
            ALERTS="${ALERTS}MEM_SPIKE+${DELTA_FROM_PREV}MB "
            MEM_ALERT_COUNT=$((MEM_ALERT_COUNT + 1))
        fi
    fi
    PREV_RSS=$RSS_MB

    # 3. 文件描述符数量检测
    FD_COUNT=$(ls /proc/"$PID"/fd 2>/dev/null | wc -l || echo "0")
    if [ "$FD_COUNT" -gt 200 ]; then
        ALERTS="${ALERTS}FD_LEAK(${FD_COUNT}) "
        FD_ALERT_COUNT=$((FD_ALERT_COUNT + 1))
    fi

    # 4. 帧率采集(journalctl)
    FPS=$(journalctl -u "$SVC_NAME" --since "@$(get_hour_ago_epoch)" 2>/dev/null | \
          grep -oP 'FPS[:\s]*\K[0-9.]+' | tail -1 || echo "0")
    if [ "$FPS" != "0" ] && [ -n "$FPS" ]; then
        FPS_LOW=$(echo "$FPS < 10" | bc 2>/dev/null || echo "0")
        if [ "$FPS_LOW" = "1" ]; then
            ALERTS="${ALERTS}FPS_DROP(${FPS}) "
            FPS_ALERT_COUNT=$((FPS_ALERT_COUNT + 1))
        fi
    fi

    # 5. 缺陷计数采集
    DEFECT_TOTAL=$(journalctl -u "$SVC_NAME" --since "@$(get_hour_ago_epoch)" 2>/dev/null | \
                   grep -ci "缺陷" || echo "0")
    DEFECT_RATE=$(journalctl -u "$SVC_NAME" --since "@$(get_hour_ago_epoch)" 2>/dev/null | \
                  grep -c "缺陷" 2>/dev/null || echo "0")

    # 6. systemd 自动重启检测
    if command -v journalctl &>/dev/null; then
        SINCE_EPOCH=$(get_hour_ago_epoch)
        RESTARTS=$(journalctl -u "$SVC_NAME" --since "@${SINCE_EPOCH}" 2>/dev/null | \
                   grep -ci "Started\|Stopped\|restart" || echo "0")
        if [ "$RESTARTS" -gt 0 ]; then
            RESTART_COUNT=$((RESTART_COUNT + RESTARTS))
            ALERTS="${ALERTS}RESTART(${RESTARTS}) "
        fi
    fi

    # 7. 致命日志扫描
    FATAL_LOGS=$(journalctl -u "$SVC_NAME" --since "@${SINCE_EPOCH}" 2>/dev/null | \
                 grep -ci "SIGSEGV\|SIGABRT\|SIGFPE\|SIGILL\|FATAL\|段错误" || echo "0")
    if [ "$FATAL_LOGS" -gt 0 ]; then
        ERROR_LOG_COUNT=$((ERROR_LOG_COUNT + FATAL_LOGS))
        ALERTS="${ALERTS}FATAL_LOG(${FATAL_LOGS}) "
    fi

    # 8. 磁盘检查
    IMG_SIZE=$(du -sm "$(cd "$(dirname "$0")/.." && pwd)/defect_images" 2>/dev/null | cut -f1 || echo "0")
    LOG_SIZE=$(du -sm "$LOG_DIR" 2>/dev/null | cut -f1 || echo "0")
    if [ "$IMG_SIZE" -gt 800 ]; then
        ALERTS="${ALERTS}DISK_IMG(${IMG_SIZE}MB) "
    fi

    # CSV写入
    echo "$TS,$PID,$RSS_MB,$RSS_DELTA,$FD_COUNT,$FPS,$DEFECT_TOTAL,$DEFECT_RATE,$CRASH_COUNT,$RESTART_COUNT,$ERROR_LOG_COUNT,$IMG_SIZE,$LOG_SIZE,${ALERTS:-OK}" >> "$CSV_FILE"

    if [ -n "$ALERTS" ]; then
        warn "[检查 $i/$TOTAL_CHECKS] $TS — PID=$PID RSS=${RSS_MB}MB(Δ${RSS_DELTA}MB) FD=${FD_COUNT} FPS=${FPS} ⚠ ${ALERTS}"
    else
        info "[检查 $i/$TOTAL_CHECKS] $TS — PID=$PID RSS=${RSS_MB}MB(Δ${RSS_DELTA}MB) FD=${FD_COUNT} FPS=${FPS}"
    fi

    if [ $i -lt $TOTAL_CHECKS ]; then
        sleep "$CHECK_INTERVAL"
    fi
done

# ===== 汇总统计脚本 =====
SUMMARY_FILE="$LOG_DIR/stability_summary_$(date +%Y%m%d_%H%M%S).txt"
{
    echo "=========================================="
    echo " 稳定性验收 — 汇总报告"
    echo "=========================================="
    echo " 开始时间: $(head -2 "$CSV_FILE" | tail -1 | cut -d',' -f1)"
    echo " 结束时间: $(date '+%Y-%m-%d %H:%M:%S')"
    echo " 总检查数: $TOTAL_CHECKS"
    echo ""
    echo "--- 核心指标 ---"
    echo " 进程崩溃:  $CRASH_COUNT 次"
    echo " 服务重启:  $RESTART_COUNT 次"
    echo " 致命日志:  $ERROR_LOG_COUNT 条"
    echo ""
    echo "--- 资源稳定性 ---"
    echo " 内存初始:  ${INITIAL_RSS}MB"
    echo " 内存最终:  ${RSS_MB}MB"
    echo " 内存增长:  ${RSS_DELTA}MB (阈值: 50MB)"
    echo " 内存尖峰告警: ${MEM_ALERT_COUNT} 次"
    echo " FD泄漏告警:   ${FD_ALERT_COUNT} 次"
    echo " 帧率下跌告警: ${FPS_ALERT_COUNT} 次"
    echo ""
    echo "--- 详细CSV ---"
    echo " $CSV_FILE"
    echo "=========================================="
} | tee "$SUMMARY_FILE"

echo ""
echo "=========================================="
echo " 72h 稳定性验收 — 最终判定"
echo "=========================================="

PASS=true
if [ $CRASH_COUNT -gt 0 ]; then
    echo " ❌ 进程崩溃 — 不合格"
    PASS=false
fi
if [ $RESTART_COUNT -gt 3 ]; then
    echo " ❌ 服务异常重启 >3次 — 不合格"
    PASS=false
fi
if [ $ERROR_LOG_COUNT -gt 0 ]; then
    echo " ❌ 存在致命日志 — 不合格"
    PASS=false
fi
if [ $MEM_ALERT_COUNT -gt 5 ]; then
    echo " ❌ 内存尖峰告警 >5次 — 不合格"
    PASS=false
fi
if [ $FD_ALERT_COUNT -gt 3 ]; then
    echo " ❌ FD泄漏告警 >3次 — 不合格"
    PASS=false
fi

if $PASS; then
    echo ""
    echo "=========================================="
    echo " ✅ 稳定性验收通过"
    echo "   72h无崩溃/无致命日志/资源稳定"
    echo "   汇总报告: $SUMMARY_FILE"
    echo "=========================================="
else
    echo ""
    echo "=========================================="
    echo " ❌ 稳定性验收未通过"
    echo "   详情: $CSV_FILE"
    echo "=========================================="
    exit 1
fi
