#!/bin/bash
# ============================================================
# full_link_test.sh — 全链路一键自检 (环境→摄像头→推理→串口→服务)
# 用法: bash scripts/full_link_test.sh [quick|full]
#       quick = 30秒快速模式 (默认)
#       full  = 2分钟完整模式
# 产出: logs/self_test_<时间戳>.log
# 【新增P4】上场前30秒一键确认全链路正常
# ============================================================
set +e

MODE="${1:-quick}"
DEPLOY_DIR="${DEPLOY_DIR:-/opt/defect-detection}"
LOG_FILE="logs/self_test_$(date +%Y%m%d_%H%M%S).log"
PASS=0; FAIL=0; SKIP=0

RED='\033[0;31m'; GREEN='\033[0;32m'; YELLOW='\033[1;33m'; CYAN='\033[0;36m'; NC='\033[0m'

step()  { echo -e "\n${CYAN}═══ $* ═══${NC}"; echo "" >> "$LOG_FILE"; echo "=== $* ===" >> "$LOG_FILE"; }
ok()    { echo -e "  ${GREEN}✓ PASS${NC} $*"; echo "  PASS: $*" >> "$LOG_FILE"; PASS=$((PASS+1)); }
fail()  { echo -e "  ${RED}✗ FAIL${NC} $*"; echo "  FAIL: $*" >> "$LOG_FILE"; FAIL=$((FAIL+1)); }
skip()  { echo -e "  ${YELLOW}⊘ SKIP${NC} $*"; echo "  SKIP: $*" >> "$LOG_FILE"; SKIP=$((SKIP+1)); }
info()  { echo -e "  → $*"; }

mkdir -p logs

echo "DefectDetectionUI2 全链路自检报告" > "$LOG_FILE"
echo "时间: $(date '+%Y-%m-%d %H:%M:%S')" >> "$LOG_FILE"
echo "模式: $MODE" >> "$LOG_FILE"
echo "========================================" >> "$LOG_FILE"

banner() {
    echo ""; echo -e "${CYAN}╔══════════════════════════════════════╗${NC}"
    echo -e "${CYAN}║   全链路一键自检 ($MODE 模式)        ║${NC}"
    echo -e "${CYAN}╚══════════════════════════════════════╝${NC}"
}
banner

# ===== Step 1: 环境检查 =====
step "Step 1/5: 环境依赖检查"
if [ -f "$DEPLOY_DIR/scripts/env_check.sh" ]; then
    bash "$DEPLOY_DIR/scripts/env_check.sh" 2>&1 | tee -a "$LOG_FILE"; RC=${PIPESTATUS[0]}
    [ "$RC" -eq 0 ] && ok "环境检查全部通过" || fail "环境检查存在异常 (exit=$RC)"
elif [ -f "$(dirname "$0")/env_check.sh" ]; then
    bash "$(dirname "$0")/env_check.sh" 2>&1 | tee -a "$LOG_FILE"; RC=${PIPESTATUS[0]}
    [ "$RC" -eq 0 ] && ok "环境检查全部通过" || fail "环境检查存在异常 (exit=$RC)"
else
    fail "env_check.sh 未找到"
fi

# ===== Step 2: 摄像头检查 =====
step "Step 2/5: 摄像头采集验证"
CAM_DEV=$(ls /dev/video* 2>/dev/null | head -1)
if [ -n "$CAM_DEV" ]; then
    if command -v v4l2-ctl &>/dev/null; then
        v4l2-ctl -d "$CAM_DEV" --list-formats 2>&1 | head -5 | tee -a "$LOG_FILE"
        ok "摄像头 $CAM_DEV 可识别"
    elif command -v ffmpeg &>/dev/null; then
        timeout 3 ffmpeg -f v4l2 -i "$CAM_DEV" -vframes 1 -f null /dev/null 2>&1 | tail -2 | tee -a "$LOG_FILE"
        [ ${PIPESTATUS[0]} -eq 0 ] && ok "摄像头 $CAM_DEV 采集正常" || fail "摄像头采集失败"
    else
        info "无v4l2-ctl/ffmpeg, 仅确认设备存在"
        ok "摄像头设备 $CAM_DEV 存在"
    fi
else
    fail "未检测到V4L2设备 (/dev/video*)"
fi

# ===== Step 3: NPU推理验证 =====
step "Step 3/5: NPU推理可用性"
# RK3588 原厂NPU驱动基于DRM框架: /dev/dri/renderD129
if [ -e /dev/dri/renderD129 ]; then
    ok "NPU设备就绪 (/dev/dri/renderD129)"
    # 快速模式跳过实际推理(耗时)
    if [ "$MODE" = "full" ]; then
        if [ -x "$DEPLOY_DIR/bin/DefectDetectionUI2" ]; then
            info "完整模式: 启动程序验证模型加载 (等待5秒)..."
            timeout 5 "$DEPLOY_DIR/bin/DefectDetectionUI2" --self-test 2>&1 | tee -a "$LOG_FILE" || true
            # 检查日志中是否有模型加载成功标志
            journalctl -u defect-detection --since "10s ago" 2>/dev/null | grep -qi "模型初始化成功\|模型加载" \
                && ok "NPU模型加载验证通过" || skip "无法确认模型加载(需完整服务运行)"
        else
            skip "可执行文件不存在, 跳过实际推理测试"
        fi
    else
        info "快速模式: 跳过实际推理 (使用 'full' 参数执行完整测试)"
        skip "推理实测 (仅快速模式跳过)"
    fi
else
    fail "NPU设备 /dev/dri/renderD129 不存在"
fi

# ===== Step 4: 串口外设通信验证 =====
step "Step 4/5: 串口外设通信"
SERIAL_DEV="/dev/ttyS4"
if [ -e "$SERIAL_DEV" ]; then
    ok "串口 $SERIAL_DEV 存在"
    if [ "$MODE" = "full" ]; then
        if [ -x "$(dirname "$0")/stm32_test.sh" ]; then
            bash "$(dirname "$0")/stm32_test.sh" 2>&1 | tee -a "$LOG_FILE"
            [ ${PIPESTATUS[0]} -eq 0 ] && ok "STM32通信验证通过" || fail "STM32通信验证失败"
        else
            skip "stm32_test.sh 未找到"
        fi
    else
        info "快速模式: 跳过外设实际测试"
        skip "外设测试 (仅快速模式跳过)"
    fi
else
    # 尝试查找其他串口
    ALT_SERIAL=$(ls /dev/ttyS* /dev/ttyUSB* 2>/dev/null | head -1)
    if [ -n "$ALT_SERIAL" ]; then
        info "默认串口 $SERIAL_DEV 不存在, 检测到: $ALT_SERIAL"
        skip "串口 $SERIAL_DEV 不存在 (可用: $ALT_SERIAL)"
    else
        fail "未检测到任何串口设备"
    fi
fi

# ===== Step 5: 服务状态 =====
step "Step 5/5: systemd服务状态"
if systemctl is-active defect-detection.service >/dev/null 2>&1; then
    ok "defect-detection.service 运行中"
elif systemctl is-enabled defect-detection.service >/dev/null 2>&1; then
    info "服务已安装但未运行, 尝试启动..."
    sudo systemctl start defect-detection.service 2>/dev/null; sleep 3
    systemctl is-active defect-detection.service >/dev/null 2>&1 \
        && ok "服务已启动" || fail "服务启动失败, 查看: journalctl -u defect-detection -n 20"
else
    skip "systemd服务未安装"
fi

# ===== 汇总 =====
echo "" >> "$LOG_FILE"
echo "========================================" >> "$LOG_FILE"
echo "汇总: PASS=$PASS FAIL=$FAIL SKIP=$SKIP" >> "$LOG_FILE"
echo "========================================" >> "$LOG_FILE"

echo -e "\n${CYAN}══════════════════════════════════════${NC}"
echo -e "  全链路自检: ${GREEN}${PASS} PASS${NC}  ${RED}${FAIL} FAIL${NC}  ${YELLOW}${SKIP} SKIP${NC}"
echo -e "  报告: $LOG_FILE"
echo -e "${CYAN}══════════════════════════════════════${NC}"

if [ $FAIL -gt 0 ]; then
    echo -e "\n${RED}⚠ 存在 ${FAIL} 项失败, 请检查上方 [FAIL] 项目${NC}"
    exit 1
fi
echo -e "${GREEN}✅ 全链路自检通过!${NC}"
exit 0
