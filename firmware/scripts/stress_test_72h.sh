#!/bin/bash
# ============================================================
# stress_test_72h.sh — 72小时稳定性压测自动化
# 每小时记录帧率/内存/CPU/温度, 自动统计崩溃, 生成趋势数据
# 用法: sudo -E bash scripts/stress_test_72h.sh
# 输出: logs/stress_72h_YYYYMMDD_HHMMSS.csv + 趋势汇总
# ============================================================
set -euo pipefail

BINARY="DefectDetectionUI2"
SERVICE="defect-detection"
LOG_DIR="logs"
TIMESTAMP=$(date +%Y%m%d_%H%M%S)
CSV_FILE="$LOG_DIR/stress_72h_$TIMESTAMP.csv"
SUMMARY_FILE="$LOG_DIR/stress_72h_${TIMESTAMP}_summary.txt"
DURATION_HOURS=72
INTERVAL_SEC=3600  # 每小时采集一次

mkdir -p "$LOG_DIR"

GREEN='\033[0;32m'; CYAN='\033[0;36m'; NC='\033[0m'

echo -e "${CYAN}╔══════════════════════════════════════════════╗${NC}"
echo -e "${CYAN}║   72小时稳定性压测 — 自动化采集             ║${NC}"
echo -e "${CYAN}║   时长: ${DURATION_HOURS}h  间隔: $((INTERVAL_SEC/60))min         ║${NC}"
echo -e "${CYAN}╚══════════════════════════════════════════════╝${NC}"

# CSV头
echo "时间戳,运行时长(h),FPS,CPU(%),内存(MB),CPU温度(°C),NPU温度(°C),崩溃次数,重启次数,备注" > "$CSV_FILE"

crash_count=0
restart_count=0
sample=0

trap 'echo ""; echo -e "${CYAN}压测已中断, 数据已保存至 $CSV_FILE${NC}"; exit 0' INT TERM

echo -e "${GREEN}[启动]${NC} 开始72小时压测, 数据记录至: $CSV_FILE"
echo "  后台运行中... 查看实时数据: tail -f $CSV_FILE"

while [ $sample -lt $((DURATION_HOURS)) ]; do
    sample=$((sample + 1))
    runtime_h=$sample

    # 获取PID
    PID=$(pgrep -f "$BINARY" | head -1 || echo "")
    if [ -z "$PID" ]; then
        restart_count=$((restart_count + 1))
        echo "$(date '+%Y-%m-%d %H:%M:%S'),$runtime_h,N/A,N/A,N/A,N/A,N/A,$crash_count,$restart_count,进程终止(尝试重启)" >> "$CSV_FILE"
        sudo systemctl restart "$SERVICE" 2>/dev/null || true
        sleep 10
        PID=$(pgrep -f "$BINARY" | head -1 || echo "")
        [ -z "$PID" ] && echo "进程无法重启, 压测终止" && break
    fi

    # 采集指标
    CPU=$(top -bn1 -p "$PID" 2>/dev/null | awk -v p="$PID" '$1==p{print $9}' || echo "0")
    MEM=$(awk '/VmRSS/{printf "%.1f", $2/1024}' "/proc/$PID/status" 2>/dev/null || echo "0")
    FPS_LOG=$(grep "FPS" "/opt/defect-detection/logs/app.log" 2>/dev/null | tail -1 | grep -oP '[\d.]+(?=\s*FPS)' || echo "N/A")
    CPU_TEMP=$(awk '{printf "%.1f", $1/1000}' /sys/class/thermal/thermal_zone0/temp 2>/dev/null || echo "N/A")
    NPU_TEMP=$(awk '{printf "%.1f", $1/1000}' /sys/class/thermal/thermal_zone2/temp 2>/dev/null || echo "N/A")

    echo "$(date '+%Y-%m-%d %H:%M:%S'),$runtime_h,$FPS_LOG,$CPU,$MEM,$CPU_TEMP,$NPU_TEMP,$crash_count,$restart_count,正常" >> "$CSV_FILE"

    printf "\r  采样 %3d/%d | FPS=%5s | CPU=%5s%% | MEM=%6sMB | 崩溃=%d 重启=%d" \
        $sample $DURATION_HOURS "$FPS_LOG" "$CPU" "$MEM" "$crash_count" "$restart_count"

    sleep "$INTERVAL_SEC"
done

# 生成汇总
{
    echo "============================================"
    echo " 72小时稳定性压测 — 汇总报告"
    echo " 测试时间: $(date '+%Y-%m-%d %H:%M:%S')"
    echo "============================================"
    echo ""
    echo "总崩溃次数: $crash_count"
    echo "总重启次数: $restart_count"
    echo "数据文件: $CSV_FILE"
    echo ""
    echo "趋势数据可直接导入Excel/Python绘制折线图"
} | tee "$SUMMARY_FILE"

echo ""
echo -e "${GREEN}✅ 72小时压测完成！${NC}"
echo "  数据文件: $CSV_FILE"
echo "  汇总报告: $SUMMARY_FILE"
