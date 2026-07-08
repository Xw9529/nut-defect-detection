#!/bin/bash
# ============================================================
# stop_stress.sh — 一键终止全部后台压测进程
# 适配硬件: RK3588 ARM64 开发板本地编译
# 用法: bash scripts/stop_stress.sh
# 功能: 终止 mem_monitor / stability_72h / disk_growth_check
# 竞赛版本: DefectDetectionUI2 v2.0
# ============================================================
set +e

GREEN='\033[0;32m'; YELLOW='\033[1;33m'; NC='\033[0m'
killed=0

kill_proc() {
    local pattern="$1" label="$2"
    local pids
    pids=$(ps -eo pid,args | grep "$pattern" | grep -v grep | awk '{print $1}')
    if [ -n "$pids" ]; then
        for pid in $pids; do
            kill "$pid" 2>/dev/null && {
                echo -e "  ${GREEN}[终止]${NC} $label (PID=$pid)"
                killed=$((killed + 1))
            }
        done
    else
        echo -e "  ${YELLOW}[跳过]${NC} $label (未运行)"
    fi
}

echo "=========================================="
echo " 停止全部压测任务"
echo "=========================================="
echo ""

kill_proc "[m]em_monitor.sh"     "mem_monitor.sh"
kill_proc "[s]tability_72h.sh"   "stability_72h.sh"
kill_proc "[d]isk_growth_check"  "disk_growth_check.sh"

echo ""
echo "已终止 $killed 个后台压测进程"
echo "=========================================="

# 确保主程序不受影响
MAIN_PID=$(pidof DefectDetectionUI2 2>/dev/null || echo "")
if [ -n "$MAIN_PID" ]; then
    echo "DefectDetectionUI2 主进程仍在运行 (PID=$MAIN_PID)"
else
    echo "注意: DefectDetectionUI2 主进程未运行"
fi
