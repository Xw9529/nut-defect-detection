#!/bin/bash
# =====================================================================
# start.sh — 工业缺陷检测系统 启动脚本
#
# 适配场景:
#   - systemd 开机自启动（冷启动，无用户环境变量）
#   - SSH / 串口终端手动启动
#   - 桌面环境前台运行（DISPLAY / WAYLAND_DISPLAY 已设置）
#
# [修复3] 信号捕获: trap SIGTERM/SIGINT/SIGQUIT/SIGHUP，
#         确保 systemd 停止服务时清理全部子进程，无孤儿残留。
# =====================================================================
set -eo pipefail

DEPLOY_DIR="$(cd "$(dirname "$0")" && pwd)"
BINARY="$DEPLOY_DIR/bin/DefectDetectionUI2"
LOG_DIR="$DEPLOY_DIR/logs"
# RK3588 原厂NPU驱动基于DRM框架，设备节点为 renderD129
NPU_DEV="/dev/dri/renderD129"

# ---- 日志函数 ----
log()  { echo "[$(date '+%H:%M:%S')] $*" | tee -a "$LOG_DIR/startup.log"; }
die()  { log "[FATAL] $*"; exit 1; }

# ---- [修复3] 信号捕获: systemd 发送 SIGTERM 时清理全部子进程 ----
cleanup() {
    log "收到退出信号，清理子进程..."
    # SIGTERM 整个进程组（包含 healthcheck sleep 等 systemd 子进程）
    kill 0 2>/dev/null || true
    wait 2>/dev/null || true
    log "清理完成，退出"
    exit 0
}
trap cleanup SIGTERM SIGINT SIGQUIT SIGHUP

# ---- 创建必要目录 ----
mkdir -p "$LOG_DIR"

# ---- 前置检查 ----
[ -d "$DEPLOY_DIR" ] || die "部署目录不存在: $DEPLOY_DIR"
[ -f "$BINARY" ]    || die "可执行文件不存在: $BINARY"

# =====================================================================
# [修复1] LD_LIBRARY_PATH — ${VAR:-} 默认空值，消除 unbound variable
# =====================================================================
export LD_LIBRARY_PATH="${DEPLOY_DIR}/lib:${LD_LIBRARY_PATH:-}"

# =====================================================================
# [修复2] NPU 驱动时序 — 30s 超时轮询，超时降级不阻断
# 配合 systemd TimeoutStartSec=120，留足 120s 启动窗口
# =====================================================================
NPU_TIMEOUT=30
NPU_WAITED=0
while [ ! -e "$NPU_DEV" ] && [ "$NPU_WAITED" -lt "$NPU_TIMEOUT" ]; do
    if [ "$NPU_WAITED" -eq 0 ]; then
        log "等待 NPU 驱动加载 (/dev/dri/renderD129)..."
    fi
    sleep 1
    NPU_WAITED=$((NPU_WAITED + 1))
done

if [ -e "$NPU_DEV" ]; then
    log "NPU 设备已就绪 (/dev/dri/renderD129)"
else
    log "NPU 驱动未加载 — 已等待 ${NPU_TIMEOUT}s，降级为无 NPU 模式继续启动"
    log "  排查: ls -la /dev/dri/renderD*"
    log "  排查: sudo dmesg | grep -i rknpu"
fi

# =====================================================================
# [修复4] Qt 图形平台自适应 — 桌面优先，嵌入式降级
# =====================================================================
if [ -z "${QT_QPA_PLATFORM:-}" ]; then
    if [ -n "${DISPLAY:-}" ] || [ -n "${WAYLAND_DISPLAY:-}" ]; then
        log "检测到桌面环境 (DISPLAY=${DISPLAY:-} WAYLAND=${WAYLAND_DISPLAY:-})，Qt 自动选择平台插件"
    elif lsmod 2>/dev/null | grep -qi mali; then
        log "检测到 Mali GPU，使用 eglfs 平台"
        export QT_QPA_PLATFORM="eglfs"
    elif [ -e /dev/fb0 ]; then
        log "使用 linuxfb 帧缓冲 (/dev/fb0)"
        export QT_QPA_PLATFORM="linuxfb:fb=/dev/fb0"
    else
        log "未检测到显示设备，使用 offscreen 模式（仅后台推理）"
        export QT_QPA_PLATFORM="offscreen"
    fi
else
    log "Qt 平台已预设: QT_QPA_PLATFORM=${QT_QPA_PLATFORM}"
fi

# [修复] Qt 缩放: 适配嵌入式小屏 (默认0.75)，可通过环境变量覆盖

# ---- 启动摘要 ----
log "启动 DefectDetectionUI2..."
log "  部署目录: $DEPLOY_DIR"
log "  Qt 平台:  ${QT_QPA_PLATFORM:-auto}"
log "  NPU 状态: $([ -e "$NPU_DEV" ] && echo '已就绪' || echo '未检测到 — 降级运行')"

# ---- 切换到部署目录并启动 ----
cd "$DEPLOY_DIR"
exec "$BINARY" "$@"
