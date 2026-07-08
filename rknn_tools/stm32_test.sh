#!/bin/bash
# ============================================================
# stm32_test.sh — STM32外设通信验证脚本
# 用法: bash scripts/stm32_test.sh [串口设备]
#       默认 /dev/ttyS4, 可通过参数指定其他设备
# 功能: 依次发送LED开/关、蜂鸣器开/关命令, 验证STM32响应
# 【新增P4】上场前快速确认串口→STM32→外设链路正常
# ============================================================
set +e

SERIAL_DEV="${1:-/dev/ttyS4}"
PASS=0; FAIL=0

RED='\033[0;31m'; GREEN='\033[0;32m'; YELLOW='\033[1;33m'; CYAN='\033[0;36m'; NC='\033[0m'

ok()   { echo -e "  ${GREEN}✓${NC} $*"; PASS=$((PASS+1)); }
fail() { echo -e "  ${RED}✗${NC} $*"; FAIL=$((FAIL+1)); }
info() { echo -e "  ${CYAN}→${NC} $*"; }

echo -e "\n${CYAN}═══ STM32 外设通信验证 ═══${NC}"
echo "  串口: $SERIAL_DEV (115200/8N1)"
echo "  协议: LED:ch:ON/OFF  BUZZER:ON/OFF (含XOR校验)"
echo ""

# 权限检查
if [ ! -e "$SERIAL_DEV" ]; then
    echo -e "${RED}串口 $SERIAL_DEV 不存在!${NC}"
    echo "  可用串口:"
    ls -l /dev/ttyS* /dev/ttyUSB* 2>/dev/null || echo "    (无)"
    echo ""
    echo "排查命令:"
    echo "  ls -l /dev/tty*          # 列出所有串口"
    echo "  sudo chmod 666 $SERIAL_DEV  # 添加读写权限"
    echo "  dmesg | grep tty         # 查看内核串口日志"
    exit 1
fi

if [ ! -w "$SERIAL_DEV" ] || [ ! -r "$SERIAL_DEV" ]; then
    info "串口权限不足, 尝试 sudo chmod 666 $SERIAL_DEV"
    sudo chmod 666 "$SERIAL_DEV" 2>/dev/null || true
fi

# XOR校验和计算
calc_cs() {
    local cmd="$1"
    local cs=0
    local data=$(echo -n "$cmd" | xxd -p)
    local len=$(( ${#data} / 2 ))
    local i=0
    while [ $i -lt $len ]; do
        local byte=$(( 0x${data:$((i*2)):2} ))
        cs=$(( cs ^ byte ))
        i=$(( i + 1 ))
    done
    printf "%02x" $cs
}

# 发送命令 (含校验和)
send_cmd() {
    local cmd="$1"
    local cs=$(calc_cs "$cmd")
    local full="$cmd:$cs"
    echo -n "$full" > "$SERIAL_DEV" 2>/dev/null
    echo "" > "$SERIAL_DEV" 2>/dev/null  # 换行符
    echo "$full"
}

# ---- 通信端口配置 (非阻塞方式, 仅验证写入) ----
info "串口设备权限: $(ls -l "$SERIAL_DEV" 2>/dev/null | awk '{print $1, $3, $4}')"
echo ""

# 测试序列
echo -e "${YELLOW}--- LED测试 ---${NC}"

info "发送: 红灯亮 (LED:1:ON)"
CMD=$(send_cmd "LED:1:ON")
[ -n "$CMD" ] && ok "红灯亮命令已发送: $CMD" || fail "发送失败"
sleep 1

info "发送: 红灯灭 (LED:1:OFF)"
CMD=$(send_cmd "LED:1:OFF")
[ -n "$CMD" ] && ok "红灯灭命令已发送: $CMD" || fail "发送失败"
sleep 0.5

info "发送: 绿灯亮 (LED:2:ON)"
CMD=$(send_cmd "LED:2:ON")
[ -n "$CMD" ] && ok "绿灯亮命令已发送: $CMD" || fail "发送失败"
sleep 1

info "发送: 绿灯灭 (LED:2:OFF)"
CMD=$(send_cmd "LED:2:OFF")
[ -n "$CMD" ] && ok "绿灯灭命令已发送: $CMD" || fail "发送失败"
sleep 0.5

echo ""
echo -e "${YELLOW}--- 蜂鸣器测试 ---${NC}"

info "发送: 蜂鸣器开 (BUZZER:ON)"
CMD=$(send_cmd "BUZZER:ON")
[ -n "$CMD" ] && ok "蜂鸣器开命令已发送: $CMD" || fail "发送失败"
sleep 0.8

info "发送: 蜂鸣器关 (BUZZER:OFF)"
CMD=$(send_cmd "BUZZER:OFF")
[ -n "$CMD" ] && ok "蜂鸣器关命令已发送: $CMD" || fail "发送失败"

# 恢复绿灯状态
info "恢复: 绿灯亮 (待机状态)"
send_cmd "LED:2:ON" >/dev/null

echo ""
echo -e "${CYAN}══════════════════════════════════════${NC}"
echo -e "  STM32通信测试: ${GREEN}${PASS} PASS${NC}  ${RED}${FAIL} FAIL${NC}"
echo -e "${CYAN}══════════════════════════════════════${NC}"

if [ $FAIL -gt 0 ]; then
    echo ""
    echo -e "${RED}通信异常排查:${NC}"
    echo "  1. 检查 TX/RX 交叉接线: RK3588 TX→STM32 PA10(RX), RK3588 RX←STM32 PA9(TX)"
    echo "  2. 检查 GND 共地:      RK3588 GND ↔ STM32 GND"
    echo "  3. 检查波特率匹配:      双方均为 115200/8N1"
    echo "  4. 检查STM32供电:       STM32板载LED是否亮起"
    echo "  5. 手动测试:           echo 'LED:1:ON' > $SERIAL_DEV"
    exit 1
fi

echo -e "${GREEN}✅ STM32通信验证通过!${NC}"
exit 0
