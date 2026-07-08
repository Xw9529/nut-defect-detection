#!/bin/bash
# ============================================================
# demo_recover.sh — 一键故障复位脚本 (P0 参赛必做)
# 用时: ≤15秒
# 步骤: 停止服务 → 清理共享内存 → 复位STM32 → 重启 → 校验
# 用法: sudo bash demo_recover.sh
# ============================================================
set -euo pipefail

SVC_NAME="defect-detection"
PROC_NAME="DefectDetectionUI2"
DEPLOY_DIR="/opt/defect-detection"
NPU_DEV="/dev/dri/renderD129"
CAM_DEV="${CAM_DEV:-/dev/video21}"
TTY_DEV="${TTY_DEV:-/dev/ttyS4}"
MAX_WAIT=15  # 总超时(秒)

RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
NC='\033[0m'

info()  { echo -e "${GREEN}[$(date +%H:%M:%S)]${NC} $*"; }
warn()  { echo -e "${YELLOW}[$(date +%H:%M:%S)]${NC} $*"; }
error() { echo -e "${RED}[$(date +%H:%M:%S)]${NC} $*"; }

START_TS=$(date +%s)
info "========== 紧急复位开始 =========="

# ===== 步骤1: 停止服务 (3秒内) =====
info "[1/5] 停止检测服务..."
systemctl stop "$SVC_NAME" 2>/dev/null || true
sleep 1
# 确保进程已退出
for i in $(seq 1 5); do
    if ! pidof "$PROC_NAME" >/dev/null 2>&1; then
        break
    fi
    warn "  等待进程退出... ($i/5)"
    killall -9 "$PROC_NAME" 2>/dev/null || true
    sleep 1
done
if pidof "$PROC_NAME" >/dev/null 2>&1; then
    error "  进程未能退出, 强制终止"
    killall -9 "$PROC_NAME" 2>/dev/null || true
    sleep 1
fi
info "  服务已停止"

# ===== 步骤2: 清理共享内存 (1秒) =====
info "[2/5] 清理共享内存..."
# 清理 System V 共享内存 (Qt可能使用)
ipcs -m 2>/dev/null | awk '/0x/{print $2}' | while read -r shmid; do
    ipcrm -m "$shmid" 2>/dev/null || true
done
# 清理 /dev/shm 下的遗留文件
rm -f /dev/shm/DefectDetection* 2>/dev/null || true
rm -f /tmp/qt_* 2>/dev/null || true
info "  共享内存已清理"

# ===== 步骤3: 复位STM32 (2秒) =====
info "[3/5] 复位STM32协处理器..."
# 尝试通过串口发送复位命令
if [ -e "$TTY_DEV" ]; then
    stty -F "$TTY_DEV" 115200 cs8 -cstopb -parenb 2>/dev/null || true
    echo "REJECT:RESET:b3" > "$TTY_DEV" 2>/dev/null || true
    sleep 1
fi
# 尝试GPIO复位 (如果配置了RST引脚)
RST_PIN="${STM32_RST_PIN:-}"
if [ -n "${RST_PIN:-}" ] && [ -d "/sys/class/gpio/gpio${RST_PIN}" ]; then
    echo "0" > "/sys/class/gpio/gpio${RST_PIN}/value" 2>/dev/null || true
    sleep 1
    echo "1" > "/sys/class/gpio/gpio${RST_PIN}/value" 2>/dev/null || true
fi
info "  STM32 复位完成"

# ===== 步骤4: 重启服务 (5秒) =====
info "[4/5] 重启检测服务..."
systemctl reset-failed "$SVC_NAME" 2>/dev/null || true
systemctl start "$SVC_NAME" 2>/dev/null || true

# 等待进程启动
WAITED=0
while [ $WAITED -lt 10 ]; do
    if pidof "$PROC_NAME" >/dev/null 2>&1; then
        info "  进程已启动 (PID=$(pidof $PROC_NAME))"
        break
    fi
    sleep 1
    WAITED=$((WAITED + 1))
done
if ! pidof "$PROC_NAME" >/dev/null 2>&1; then
    error "  进程启动超时 (10s)"
    exit 1
fi

# ===== 步骤5: 校验核心状态 (4秒) =====
info "[5/5] 校验核心状态..."
PASS=0; FAIL=0

# 5a. 进程存活
if pidof "$PROC_NAME" >/dev/null 2>&1; then
    info "  ✓ 进程运行中"
    PASS=$((PASS + 1))
else
    error "  ✗ 进程未运行"
    FAIL=$((FAIL + 1))
fi

# 5b. NPU设备
if [ -e "$NPU_DEV" ]; then
    info "  ✓ NPU驱动已加载"
    PASS=$((PASS + 1))
else
    warn "  ⚠ NPU设备不存在 (降级运行)"
fi

# 5c. 摄像头
if [ -e "$CAM_DEV" ]; then
    info "  ✓ 摄像头设备存在"
    PASS=$((PASS + 1))
else
    warn "  ⚠ 摄像头设备不存在"
fi

# 5d. 串口
if [ -e "$TTY_DEV" ]; then
    info "  ✓ STM32串口设备存在"
    PASS=$((PASS + 1))
else
    warn "  ⚠ 串口设备不存在 (外设不可用)"
fi

ELAPSED=$(($(date +%s) - START_TS))
echo ""
info "========== 复位完成 =========="
info "  耗时: ${ELAPSED}s (上限: ${MAX_WAIT}s)"
info "  校验: ${PASS}项通过, ${FAIL}项失败"
echo ""

if [ $FAIL -gt 0 ]; then
    error "存在 ${FAIL} 项校验失败, 请检查硬件连接"
    exit 1
fi

exit 0
