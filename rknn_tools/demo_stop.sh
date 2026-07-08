#!/bin/bash
# ============================================================
# demo_stop.sh — 竞赛现场一键停止演示
# 用法: sudo bash demo_stop.sh
# ============================================================
set -euo pipefail

GREEN='\033[0;32m'; RED='\033[0;31m'; NC='\033[0m'
info() { echo -e "${GREEN}[INFO]${NC} $*"; }
err()  { echo -e "${RED}[ERR]${NC}  $*"; }

[ "$(id -u)" -eq 0 ] || { err "请用 sudo 运行此脚本"; exit 1; }

# 统计本次运行数据
START_TIME=$(systemctl show defect-detection -p ActiveEnterTimestamp 2>/dev/null | cut -d= -f2 || echo "未知")
RESTART_COUNT=$(systemctl show defect-detection -p NRestarts 2>/dev/null | cut -d= -f2 || echo "0")

echo ""
echo "============================================"
echo "  演示停止统计"
echo "============================================"
echo "  服务启动时间: ${START_TIME:-未知}"
echo "  崩溃重启次数: ${RESTART_COUNT:-0}"
echo ""

# 统计缺陷数
DEFECT_COUNT=$(journalctl -u defect-detection --no-pager 2>/dev/null | grep -c "缺陷记录已写入" || echo "0")
echo "  累计缺陷记录: ${DEFECT_COUNT} 条"
echo ""

# 统计帧率
AVG_FPS=$(journalctl -u defect-detection --no-pager 2>/dev/null | grep "帧率：" | tail -20 | sed 's/.*帧率：\([0-9]*\).*/\1/' | awk '{sum+=$1; n++} END {if(n>0) printf "%.1f", sum/n; else print "--"}')
echo "  平均帧率: ${AVG_FPS} FPS"
echo ""

# 停止服务
info "正在停止服务..."
systemctl stop defect-detection
sleep 1

if systemctl is-active --quiet defect-detection 2>/dev/null; then
    err "服务停止失败！"
    exit 1
else
    info "服务已停止 ✓"
    echo ""
    echo "============================================"
    echo "  演示结束，系统已安全退出"
    echo "============================================"
fi
