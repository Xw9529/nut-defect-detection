#!/bin/bash
# ============================================================
# benchmark.sh — 性能数据自动采集工具
# 运行3分钟自动采集FPS/CPU/内存/NPU数据，输出可直接粘贴到性能测试报告
# 用法: sudo -E bash scripts/benchmark.sh [持续时间秒, 默认180]
# 输出: 控制台表格 + logs/benchmark_YYYYMMDD_HHMMSS.log
# ============================================================
set -euo pipefail

DURATION=${1:-180}
BINARY="DefectDetectionUI2"
LOG_DIR="logs"
OUTPUT_FILE="$LOG_DIR/benchmark_$(date +%Y%m%d_%H%M%S).log"
mkdir -p "$LOG_DIR"

RED='\033[0;31m'; GREEN='\033[0;32m'; CYAN='\033[0;36m'; NC='\033[0m'

echo -e "${CYAN}╔══════════════════════════════════════════════╗${NC}"
echo -e "${CYAN}║   DefectDetectionUI2 性能基准测试            ║${NC}"
echo -e "${CYAN}║   持续时间: ${DURATION}s                          ║${NC}"
echo -e "${CYAN}╚══════════════════════════════════════════════╝${NC}"
echo ""

# 检查进程
PID=$(pgrep -f "$BINARY" | head -1 || echo "")
if [ -z "$PID" ]; then
    echo -e "${RED}[错误] $BINARY 未运行，请先启动检测系统${NC}"
    echo "  启动命令: sudo systemctl start defect-detection"
    exit 1
fi
echo -e "${GREEN}[1/4]${NC} 目标进程: PID=$PID"

# 采集数据
echo -e "${GREEN}[2/4]${NC} 开始采集数据 (${DURATION}秒)..."
CPU_SAMPLES=""
MEM_SAMPLES=""
FPS_SAMPLES=""
INTERVAL=3  # 每3秒采样一次
ELAPSED=0

while [ $ELAPSED -lt $DURATION ]; do
    # CPU占用率
    CPU=$(top -bn1 -p "$PID" 2>/dev/null | awk -v pid="$PID" '$1==pid{print $9}' || echo "0")
    CPU=${CPU:-0}
    CPU_SAMPLES="$CPU_SAMPLES $CPU"

    # 内存占用(KB)
    MEM=$(awk '/VmRSS/{print $2}' "/proc/$PID/status" 2>/dev/null || echo "0")
    MEM=${MEM:-0}
    MEM_SAMPLES="$MEM_SAMPLES $MEM"

    # 帧率(从日志提取最近一次FPS)
    LOG_DIR_ACTUAL=$(grep -r "LogDir" config/system_config.ini 2>/dev/null | head -1 | cut -d= -f2 | tr -d ' ' || echo "logs")
    LOG_DIR_ACTUAL="${LOG_DIR_ACTUAL:-logs}"
    APP_LOG="$LOG_DIR_ACTUAL/app.log"
    FPS_LINE=""
    [ -f "/opt/defect-detection/$APP_LOG" ] && FPS_LINE=$(grep "FPS" "/opt/defect-detection/$APP_LOG" 2>/dev/null | tail -1 || echo "")
    [ -z "$FPS_LINE" ] && FPS_LINE="N/A"
    FPS_SAMPLES="$FPS_SAMPLES $FPS_LINE"

    sleep $INTERVAL
    ELAPSED=$((ELAPSED + INTERVAL))
    printf "\r  已采集: %3d/%ds" $ELAPSED $DURATION
done
echo ""

# NPU负载
echo -e "${GREEN}[3/4]${NC} 读取NPU/温度数据..."
NPU_LOAD="N/A"
[ -f /sys/kernel/debug/rknpu/load ] && NPU_LOAD=$(cat /sys/kernel/debug/rknpu/load 2>/dev/null | head -1 || echo "N/A")
CPU_TEMP="N/A"
[ -f /sys/class/thermal/thermal_zone0/temp ] && CPU_TEMP=$(awk '{printf "%.1f", $1/1000}' /sys/class/thermal/thermal_zone0/temp 2>/dev/null || echo "N/A")
NPU_TEMP="N/A"
[ -f /sys/class/thermal/thermal_zone2/temp ] && NPU_TEMP=$(awk '{printf "%.1f", $1/1000}' /sys/class/thermal/thermal_zone2/temp 2>/dev/null || echo "N/A")

# 计算统计
echo -e "${GREEN}[4/4]${NC} 计算统计数据..."
calc_avg() {
    local sum=0 cnt=0
    for v in $1; do
        [ "$v" = "N/A" ] && continue
        sum=$(echo "$sum + $v" | bc -l 2>/dev/null || echo "$sum")
        cnt=$((cnt + 1))
    done
    [ $cnt -gt 0 ] && echo "scale=2; $sum / $cnt" | bc -l 2>/dev/null || echo "N/A"
}

AVG_CPU=$(calc_avg "$CPU_SAMPLES")
AVG_MEM=$(calc_avg "$MEM_SAMPLES")
AVG_MEM_MB=$(echo "scale=1; $AVG_MEM / 1024" | bc -l 2>/dev/null || echo "N/A")

# 输出
{
echo ""
echo "============================================"
echo " DefectDetectionUI2 性能基准测试报告"
echo " 测试时间: $(date '+%Y-%m-%d %H:%M:%S')"
echo " 持续时间: ${DURATION}s"
echo "============================================"
echo ""
echo "--- 性能数据汇总 ---"
printf "  %-20s : %s %%\n"   "平均CPU占用率"  "$AVG_CPU"
printf "  %-20s : %s MB\n"  "平均物理内存"    "$AVG_MEM_MB"
printf "  %-20s : %s\n"     "NPU负载"         "$NPU_LOAD"
printf "  %-20s : %s °C\n"  "CPU温度"         "$CPU_TEMP"
printf "  %-20s : %s °C\n"  "NPU温度"         "$NPU_TEMP"
echo ""
echo "--- 原始采样数据 (间隔${INTERVAL}s) ---"
echo "CPU占用率(%): $CPU_SAMPLES"
echo "物理内存(KB): $MEM_SAMPLES"
echo ""
echo "> 以上数据可直接粘贴到 docs/性能测试报告.md 对应表格中"
} | tee "$OUTPUT_FILE"

echo ""
echo -e "${GREEN}✅ 基准测试完成！${NC}"
echo "  详细报告: $OUTPUT_FILE"
