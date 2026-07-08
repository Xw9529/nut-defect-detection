#!/bin/bash
# ================================================================
# demo_sound_light.sh — 声光联动演示脚本 (竞赛现场演示用)
# 模拟完整的缺陷检测→分级告警→舵机剔除→灯光联动 全流程
#
# 用法: sudo bash demo_sound_light.sh [cycle_count]
#       默认3轮循环, 每轮间隔3秒
#       需要STM32串口连接(/dev/ttyS9), 无STM32时仅日志模拟
# ================================================================

SERIAL_PORT="${STM32_PORT:-/dev/ttyS9}"
BAUD=115200
CYCLES="${1:-3}"
INTERVAL=3

# 颜色输出
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
BLUE='\033[0;34m'
NC='\033[0m'

echo "========================================"
echo "  工业缺陷检测系统 — 声光联动演示 v2.1"
echo "  串口: $SERIAL_PORT"
echo "  循环: $CYCLES 轮"
echo "========================================"

# XOR校验和计算
xor_checksum() {
    local str="$1"
    local sum=0
    for ((i=0; i<${#str}; i++)); do
        sum=$((sum ^ $(printf '%d' "'${str:$i:1}")))
    done
    printf "%02x" $sum
}

# 发送串口命令
send_cmd() {
    local cmd="$1"
    local chk=$(xor_checksum "$cmd")
    local full_cmd="${cmd}:${chk}"
    echo -e "${full_cmd}\r" > "$SERIAL_PORT" 2>/dev/null
    echo "  [串口] → $full_cmd"
}

# ================================================================
# 告警等级说明:
#   L0 = 良品:   绿灯闪1次 + 蜂鸣器静默
#   L1 = 一般缺陷: 黄灯(红+绿) + 短鸣2次(200ms×2)
#   L2 = 严重缺陷: 红灯闪3次 + 急促长鸣(500ms×3) + 舵机剔除
# ================================================================

demo_light_level() {
    local level="$1"
    local desc="$2"

    echo ""
    echo -e "${YELLOW}━━━ 演示: $desc ━━━${NC}"

    case $level in
        0)  # 良品 — 绿灯
            echo -e "${GREEN}  [LED] 绿灯闪烁 (良品通过)${NC}"
            send_cmd "LED:2:ON"
            sleep 0.5
            send_cmd "LED:2:OFF"
            send_cmd "LED:1:OFF"
            send_cmd "BUZZER:OFF"
            ;;

        1)  # 一般缺陷 — 黄灯+短鸣
            echo -e "${YELLOW}  [LED] 黄灯(红+绿同时亮) — 一般缺陷${NC}"
            send_cmd "LED:1:ON"
            send_cmd "LED:2:ON"
            sleep 0.3
            echo -e "${YELLOW}  [蜂鸣器] 短鸣2次 (200ms×2)${NC}"
            send_cmd "BUZZER:ON"
            sleep 0.2
            send_cmd "BUZZER:OFF"
            sleep 0.2
            send_cmd "BUZZER:ON"
            sleep 0.2
            send_cmd "BUZZER:OFF"
            sleep 0.3
            send_cmd "LED:1:OFF"
            send_cmd "LED:2:OFF"
            echo -e "${YELLOW}  [舵机] Servo2 一般缺陷剔除 (45°)${NC}"
            send_cmd "SERVO:2:45"
            sleep 0.8
            send_cmd "SERVO:2:90"
            ;;

        2)  # 严重缺陷 — 红灯+急促长鸣+舵机剔除
            echo -e "${RED}  [LED] 红灯闪烁 — ⚠ 严重缺陷!${NC}"
            for i in 1 2 3; do
                send_cmd "LED:1:ON"
                sleep 0.5
                send_cmd "LED:1:OFF"
                sleep 0.2
            done
            echo -e "${RED}  [蜂鸣器] 急促长鸣 (500ms×3)${NC}"
            for i in 1 2 3; do
                send_cmd "BUZZER:ON"
                sleep 0.5
                send_cmd "BUZZER:OFF"
                sleep 0.2
            done
            echo -e "${RED}  [舵机] Servo1 严重缺陷剔除 (135°)${NC}"
            send_cmd "SERVO:1:135"
            sleep 1.0
            send_cmd "SERVO:1:90"
            ;;
    esac

    # 复位：所有LED灭，蜂鸣器关
    sleep 0.5
    send_cmd "LED:1:OFF"
    send_cmd "LED:2:OFF"
    send_cmd "BUZZER:OFF"
}

# ================================================================
# 主演示循环
# ================================================================
echo ""
echo "开始演示循环 ($CYCLES 轮, 间隔${INTERVAL}秒)..."
echo "按 Ctrl+C 停止"
echo ""

for ((cycle=1; cycle<=CYCLES; cycle++)); do
    echo ""
    echo -e "${BLUE}══════ 第 $cycle/$CYCLES 轮 ══════${NC}"

    # 模拟工件到位
    echo -e "${GREEN}[工件] 模拟TCRT5000触发 — 工件到位${NC}"
    send_cmd "WORKPIECE:READY"

    # 模拟检测结果序列: 正常 → 一般缺陷 → 正常 → 严重缺陷
    if [ $((cycle % 4)) -eq 0 ]; then
        demo_light_level 2 "严重缺陷(缺口/broken) → L2剔除"
    elif [ $((cycle % 4)) -eq 2 ]; then
        demo_light_level 1 "一般缺陷(划痕/scratch) → L1剔除"
    else
        demo_light_level 0 "正常品 → 绿灯通过"
    fi

    # 自动补光演示
    echo -e "${BLUE}  [补光] 自适应光照调节 (模拟BH1750读数)${NC}"
    send_cmd "LIGHT:AUTO"

    sleep "$INTERVAL"
done

echo ""
echo "========================================"
echo "  演示完成! 共 $CYCLES 轮"
echo "  正常品: $(( (CYCLES+1)/2 )) 件"
echo "  缺陷品: $(( CYCLES/2 )) 件"
echo "========================================"

# 恢复初始状态
send_cmd "LED:1:OFF"
send_cmd "LED:2:OFF"
send_cmd "BUZZER:OFF"
send_cmd "SERVO:1:90"
send_cmd "SERVO:2:90"
send_cmd "LIGHT:AUTO"
echo "所有外设已复位"
