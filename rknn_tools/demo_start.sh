#!/bin/bash
# ============================================================
# demo_start.sh — 竞赛现场一键启动演示
# 用法: sudo bash demo_start.sh
# ============================================================
set -euo pipefail

GREEN='\033[0;32m'; RED='\033[0;31m'; YELLOW='\033[1;33m'; NC='\033[0m'
info() { echo -e "${GREEN}[INFO]${NC} $*"; }
err()  { echo -e "${RED}[ERR]${NC}  $*"; }

# 权限检查
[ "$(id -u)" -eq 0 ] || { err "请用 sudo 运行此脚本 (GPIO/NPU 需要 root 权限)"; exit 1; }

echo ""
echo "============================================"
echo "  DefectDetectionUI2 — 工业缺陷检测系统"
echo "  RK3588 · Qt5 · RKNN NPU · RGA 加速"
echo "============================================"
echo ""

# 检查是否已运行
if systemctl is-active --quiet defect-detection 2>/dev/null; then
    info "服务已在运行，先停止..."
    systemctl stop defect-detection
    sleep 1
fi

# NPU 驱动检查 (RK3588 DRM框架: /dev/dri/renderD129)
if [ ! -e /dev/dri/renderD129 ]; then
    err "NPU 设备 /dev/dri/renderD129 不存在！请加载 RKNN DRM 驱动"
    err "排查: ls -la /dev/dri/renderD*"
    err "排查: sudo dmesg | grep -i rknpu"
    exit 1
fi
info "NPU 驱动: 已加载 (/dev/dri/renderD129)"

# 启动 systemd 服务
info "启动服务..."
systemctl start defect-detection

# 等待确认
sleep 3
if systemctl is-active --quiet defect-detection; then
    info "服务启动成功 ✓"
else
    err "服务启动失败！查看日志: journalctl -u defect-detection -n 20"
    err ""
    err "常见原因:"
    err "  1. 模型文件缺失 → 检查 model/best_final_int8.rknn"
    err "  2. 配置文件错误 → 检查 config/system_config.ini"
    err "  3. 摄像头未连接 → ls /dev/video*"
    exit 1
fi

# 实时日志
info ""
info "快捷键提示:"
info "  Ctrl+C 退出日志查看 (不停止服务)"
info "  停止服务: sudo bash demo_stop.sh"
info ""
echo "--- 实时日志 ---"
journalctl -u defect-detection -f --no-pager
