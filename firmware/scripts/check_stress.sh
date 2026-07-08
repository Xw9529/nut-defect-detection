#!/bin/bash
# ============================================================
# check_stress.sh — 查询后台压测任务状态
# 适配硬件: RK3588 ARM64 开发板本地编译
# 用法: bash scripts/check_stress.sh
# 功能: 检查 mem_monitor / stability_72h / 主进程存活状态
# 竞赛版本: DefectDetectionUI2 v2.0
# ============================================================
set +e

RED='\033[0;31m'; GREEN='\033[0;32m'; YELLOW='\033[1;33m'; NC='\033[0m'
ok()  { echo -e "  ${GREEN}[存活]${NC} PID=$1  $2"; }
dead(){ echo -e "  ${RED}[终止]${NC} $*"; }

echo "=========================================="
echo " 压测任务状态检查"
echo " 时间: $(date '+%Y-%m-%d %H:%M:%S')"
echo "=========================================="
echo ""

# ---- mem_monitor.sh ----
MEM_PID=$(ps -eo pid,args | grep "[m]em_monitor.sh" | awk '{print $1}' | head -1)
if [ -n "$MEM_PID" ]; then
    ELAPSED=$(ps -p "$MEM_PID" -o etime= 2>/dev/null | tr -d ' ')
    ok "$MEM_PID" "mem_monitor.sh  运行时间: ${ELAPSED}"
    # 最新csv
    CSV=$(ls -t /opt/defect-detection/logs/mem_monitor_*.csv 2>/dev/null | head -1)
    [ -n "$CSV" ] && echo "    最新数据: $CSV"
    [ -n "$CSV" ] && echo "    最近3行:" && tail -3 "$CSV" | while read line; do echo "      $line"; done
else
    dead "mem_monitor.sh 未运行"
fi

echo ""

# ---- stability_72h.sh ----
STAB_PID=$(ps -eo pid,args | grep "[s]tability_72h.sh" | awk '{print $1}' | head -1)
if [ -n "$STAB_PID" ]; then
    ELAPSED=$(ps -p "$STAB_PID" -o etime= 2>/dev/null | tr -d ' ')
    ok "$STAB_PID" "stability_72h.sh 运行时间: ${ELAPSED}"
    LOG=$(ls -t /opt/defect-detection/logs/stability_72h_*.log 2>/dev/null | head -1)
    [ -n "$LOG" ] && echo "    日志: $LOG"
    [ -n "$LOG" ] && echo "    最近检查:" && tail -3 "$LOG" | while read line; do echo "      $line"; done
else
    dead "stability_72h.sh 未运行"
fi

echo ""

# ---- 主进程 ----
MAIN_PID=$(pidof DefectDetectionUI2 2>/dev/null || echo "")
if [ -n "$MAIN_PID" ]; then
    RSS_KB=$(ps -p "$MAIN_PID" -o rss= 2>/dev/null || echo "0")
    RSS_MB=$((RSS_KB / 1024))
    UPTIME=$(ps -p "$MAIN_PID" -o etime= 2>/dev/null | tr -d ' ')
    echo -e " ${GREEN}[运行]${NC} DefectDetectionUI2  PID=$MAIN_PID  RSS=${RSS_MB}MB  运行=${UPTIME}"
else
    echo -e " ${RED}[停止]${NC} DefectDetectionUI2 未运行"
fi

echo ""
echo "=========================================="
echo " 管理命令:"
echo "  启动: setsid bash mem_monitor.sh --with-prom </dev/null &>/dev/null &"
echo "  停止: bash scripts/stop_stress.sh"
echo "  磁盘: bash scripts/disk_growth_check.sh"
echo "=========================================="
