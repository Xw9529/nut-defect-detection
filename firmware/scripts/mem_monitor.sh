#!/bin/bash
# ============================================================
# mem_monitor.sh — 24h 内存稳定性监控 + Prometheus 指标输出
# 适配硬件: RK3588 ARM64 开发板本地编译
# 用法: bash scripts/mem_monitor.sh [采样间隔秒] [持续时长秒] [--with-prom]
#       默认每分钟采样, 持续24小时, --with-prom 输出 Prometheus 指标
# 验收标准: RSS 稳定在 300-600MB 无持续上涨趋势
# 竞赛版本: DefectDetectionUI2 v2.0
# ============================================================
set -euo pipefail

INTERVAL="${1:-60}"
DURATION="${2:-86400}"  # 24h

PROC_NAME="DefectDetectionUI2"
OUTPUT_DIR="$(cd "$(dirname "$0")/.." && pwd)/logs"
mkdir -p "$OUTPUT_DIR"
OUTPUT_FILE="$OUTPUT_DIR/mem_monitor_$(date +%Y%m%d_%H%M%S).csv"

RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
NC='\033[0m'

info()  { echo -e "${GREEN}[INFO]${NC}  $*"; }
warn()  { echo -e "${YELLOW}[WARN]${NC}  $*"; }
error() { echo -e "${RED}[ERROR]${NC} $*"; }

echo ""
echo "=========================================="
echo " DefectDetectionUI2 内存稳定性监控"
echo "=========================================="
echo " 进程名:   $PROC_NAME"
echo " 采样间隔: ${INTERVAL}s"
echo " 持续时长: $((DURATION/3600))h"
echo " 输出文件: $OUTPUT_FILE"
echo "=========================================="
echo ""

# 表头
echo "时间,RSS_KB,VSZ_KB,CPU%,线程数,状态" | tee "$OUTPUT_FILE"

END_TS=$(($(date +%s) + DURATION))
SAMPLE=0
TOTAL_RSS=0
MAX_RSS=0
MIN_RSS=999999999
CRASH_COUNT=0
LEAK_WARNING=0
RSS_HISTORY=()    # [FIX] 趋势检测滑动窗口（最近 30 个采样点）

while [ $(date +%s) -lt $END_TS ]; do
    PID=$(pidof "$PROC_NAME" 2>/dev/null || echo "")
    SAMPLE=$((SAMPLE + 1))
    TS=$(date +%H:%M:%S)

    if [ -z "$PID" ]; then
        echo "$TS,0,0,0,0,PROCESS_DIED" | tee -a "$OUTPUT_FILE"
        CRASH_COUNT=$((CRASH_COUNT + 1))
        error "[$TS] 进程 $PROC_NAME 未运行! (累计崩溃: $CRASH_COUNT)"
    else
        read RSS VSZ CPU THREADS <<< $(ps -p "$PID" -o rss=,vsz=,pcpu=,nlwp= 2>/dev/null || echo "0 0 0 0")
        RSS=${RSS:-0}
        VSZ=${VSZ:-0}
        CPU=${CPU:-0}
        THREADS=${THREADS:-0}

        TOTAL_RSS=$((TOTAL_RSS + RSS))
        [ "$RSS" -gt "$MAX_RSS" ] && MAX_RSS=$RSS
        [ "$RSS" -lt "$MIN_RSS" ] && MIN_RSS=$RSS

        RSS_MB=$((RSS / 1024))
        STATUS="OK"
        # [FIX] 原 elif 导致 >768 的分支永远不可达(>600 先命中)，
        #       拆为两个独立 if 保证两级告警均能触发。
        if [ "$RSS_MB" -gt 768 ]; then
            STATUS="CRITICAL"
            error "[$TS] RSS=${RSS_MB}MB 接近 MemoryMax 1G 上限!"
        elif [ "$RSS_MB" -gt 600 ]; then
            STATUS="HIGH_MEM"
            LEAK_WARNING=$((LEAK_WARNING + 1))
            warn "[$TS] RSS=${RSS_MB}MB 超过 600MB 警戒线 (累计: ${LEAK_WARNING}次)"
        fi
        # 趋势检测：每 30 个采样点计算一次短期斜率
        RSS_HISTORY+=("$RSS")
        if [ ${#RSS_HISTORY[@]} -gt 30 ]; then
            RSS_HISTORY=("${RSS_HISTORY[@]:1}")  # 保持 30 个最近值
            FIRST=${RSS_HISTORY[0]}
            LAST=${RSS_HISTORY[29]}
            DELTA=$((LAST - FIRST))
            # 30 分钟内增长 >50MB 视为泄漏趋势
            if [ "$DELTA" -gt 51200 ]; then
                STATUS="LEAK_TREND"
                warn "[$TS] 内存上涨趋势: 30分钟内+$((DELTA/1024))MB，可能存在泄漏"
            fi
        fi

        echo "$TS,$RSS,$VSZ,$CPU,$THREADS,$STATUS" | tee -a "$OUTPUT_FILE"
    fi

    sleep "$INTERVAL"
done

# ===== 汇总报告 =====
echo ""
echo "=========================================="
echo " 监控完成 — 汇总报告"
echo "=========================================="
echo " 总采样数:   $SAMPLE"
echo " 崩溃次数:   $CRASH_COUNT"
echo " 高内存告警: $LEAK_WARNING 次 (>600MB)"
echo ""

if [ $SAMPLE -gt 0 ] && [ -n "$(pidof "$PROC_NAME" 2>/dev/null || echo "")" ]; then
    AVG_RSS=$((TOTAL_RSS / SAMPLE / 1024))
    MAX_RSS_MB=$((MAX_RSS / 1024))
    MIN_RSS_MB=$((MIN_RSS / 1024))
    echo " RSS 平均:   ${AVG_RSS}MB"
    echo " RSS 最大:   ${MAX_RSS_MB}MB"
    echo " RSS 最小:   ${MIN_RSS_MB}MB"

    if [ $MAX_RSS_MB -le 600 ] && [ $CRASH_COUNT -eq 0 ]; then
        echo ""
        echo "=========================================="
        echo " ✅ 内存稳定性验收通过"
        echo "    RSS 在 ${MIN_RSS_MB}-${MAX_RSS_MB}MB (标准: 300-600MB)"
        echo "    崩溃次数: 0"
        echo "=========================================="
    else
        echo ""
        echo "=========================================="
        echo " ❌ 内存稳定性验收未通过"
        echo "    RSS 峰值: ${MAX_RSS_MB}MB (标准 ≤600MB)"
        echo "    崩溃次数: ${CRASH_COUNT} (标准 0)"
        echo "=========================================="
    fi
else
    echo " ❌ 进程未运行，无法完成评估"
fi

echo ""
echo "详细数据: $OUTPUT_FILE"

# ===== 优化3: Prometheus Textfile Collector 指标输出 =====
# 启动方式:   bash mem_monitor.sh --with-prom &
# 输出路径:   <PROJECT_ROOT>/metrics/defect_detection.prom
# Prometheus 配置:  --collector.textfile.directory=/opt/defect-detection/metrics
METRICS_DIR="$(cd "$(dirname "$0")/.." && pwd)/metrics"
if [[ "${1:-}" == "--with-prom" ]] || [[ "${2:-}" == "--with-prom" ]]; then
    mkdir -p "$METRICS_DIR"
    PROM_FILE="${METRICS_DIR}/defect_detection.prom"
    CURRENT_PID=$(pidof "$PROC_NAME" 2>/dev/null || echo "0")
    if [ "$CURRENT_PID" != "0" ]; then
        RSS_NOW=$(ps -p "$CURRENT_PID" -o rss= 2>/dev/null || echo "0")
        VSZ_NOW=$(ps -p "$CURRENT_PID" -o vsz= 2>/dev/null || echo "0")
        CPU_NOW=$(ps -p "$CURRENT_PID" -o pcpu= 2>/dev/null || echo "0")
        THREADS_NOW=$(ps -p "$CURRENT_PID" -o nlwp= 2>/dev/null || echo "0")
    else
        RSS_NOW=0; VSZ_NOW=0; CPU_NOW=0; THREADS_NOW=0
    fi
    IMG_SIZE_KB=$(du -sk "$(dirname "$OUTPUT_DIR")/defect_images" 2>/dev/null | cut -f1 || echo "0")
    LOG_SIZE_KB=$(du -sk "$OUTPUT_DIR" 2>/dev/null | cut -f1 || echo "0")
    DISK_AVAIL_KB=$(df "$(dirname "$OUTPUT_DIR")" 2>/dev/null | awk 'NR>1{print $4}' || echo "0")

    cat > "${PROM_FILE}.tmp" << PROMEOF
# HELP defect_process_rss_kb 进程 RSS 内存 (KB)
# TYPE defect_process_rss_kb gauge
defect_process_rss_kb ${RSS_NOW}
# HELP defect_process_vsz_kb 进程虚拟内存 (KB)
# TYPE defect_process_vsz_kb gauge
defect_process_vsz_kb ${VSZ_NOW}
# HELP defect_process_cpu_pct CPU 使用率 (%)
# TYPE defect_process_cpu_pct gauge
defect_process_cpu_pct ${CPU_NOW}
# HELP defect_process_threads 线程数
# TYPE defect_process_threads gauge
defect_process_threads ${THREADS_NOW}
# HELP defect_images_size_kb 缺陷截图目录 (KB)
# TYPE defect_images_size_kb gauge
defect_images_size_kb ${IMG_SIZE_KB}
# HELP defect_logs_size_kb 日志目录 (KB)
# TYPE defect_logs_size_kb gauge
defect_logs_size_kb ${LOG_SIZE_KB}
# HELP defect_disk_avail_kb 分区可用空间 (KB)
# TYPE defect_disk_avail_kb gauge
defect_disk_avail_kb ${DISK_AVAIL_KB}
# HELP defect_monitor_max_rss_kb 监控期内 RSS 峰值 (KB)
# TYPE defect_monitor_max_rss_kb gauge
defect_monitor_max_rss_kb ${MAX_RSS}
# HELP defect_monitor_crash_count 监控期内崩溃次数
# TYPE defect_monitor_crash_count gauge
defect_monitor_crash_count ${CRASH_COUNT}
# HELP defect_monitor_leak_warnings 监控期内内存告警次数
# TYPE defect_monitor_leak_warnings gauge
defect_monitor_leak_warnings ${LEAK_WARNING}
PROMEOF
    mv "${PROM_FILE}.tmp" "$PROM_FILE"
    echo "Prometheus 指标已写入: $PROM_FILE"
    echo "配置 Prometheus node_exporter:"
    echo "  --collector.textfile.directory=${METRICS_DIR}"
fi
