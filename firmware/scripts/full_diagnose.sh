#!/bin/bash
# ============================================================
# full_diagnose.sh — 一键综合诊断脚本 v3.0
# 适配硬件: RK3588 ARM64 + STM32F103C8T6
# 用法: bash scripts/full_diagnose.sh
# 功能:
#   1. 系统环境检查 (OS/内核/CPU/内存/磁盘)
#   2. NPU 状态检查 (RK3588 DRM: /dev/dri/renderD129)
#   3. RGA 状态检查 (/dev/rga)
#   4. 摄像头设备检查 (/dev/video*)
#   5. 串口检查 (/dev/ttyS4 存在性/权限/STM32通信)
#   6. SELFTEST 自检 (串口→STM32)
#   7. SENSOR:GET 查询 (BH1750 lux + 槽位计数)
#   8. Qt5 / OpenCV / RKNN Runtime 库检查
#   9. systemd 服务状态检查
#  10. 磁盘空间与内存检查
#  11. 每项: 绿色 [OK] 或 红色 [FAIL] + 修复建议
#  12. 最终健康评分: PASS/FAIL/WARN 统计
#  13. 生成时间戳报告: logs/diagnose_YYYYMMDD_HHMMSS.log
#  14. Bash 最佳实践: set -euo pipefail, trap cleanup, 彩色输出
# 竞赛版本: DefectDetectionUI2 v2.0
# ============================================================
set -euo pipefail

# ---- 配置 ----
SERIAL_DEV="${SERIAL_DEV:-/dev/ttyS4}"
SERIAL_BAUD="${SERIAL_BAUD:-115200}"
DEPLOY_DIR="${DEPLOY_DIR:-/opt/defect-detection}"
PROJECT_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
LOG_DIR="${PROJECT_ROOT}/logs"
TIMESTAMP=$(date +%Y%m%d_%H%M%S)
REPORT_FILE="${LOG_DIR}/diagnose_${TIMESTAMP}.log"
HOSTNAME_SHORT=$(hostname 2>/dev/null || echo "unknown")

# ---- 颜色定义 ----
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
CYAN='\033[0;36m'
BOLD='\033[1m'
NC='\033[0m'

# ---- 计数器 ----
PASS=0
FAIL=0
WARN=0
SKIP=0
TOTAL=0

# ---- 临时文件跟踪 (用于 trap cleanup) ----
TEMP_FILES=()

# ============================================================
# 工具函数
# ============================================================

# 日志同时输出到终端和报告文件
log_raw() {
    echo -e "$*" | tee -a "$REPORT_FILE"
}

# 检查项: 通过 → PASS, 失败 → FAIL, 跳过 → SKIP
# 用法: check "描述" <命令>
#       check "描述" <命令> "修复建议"
check() {
    local desc="$1"
    local test_cmd="$2"
    local fix_hint="${3:-}"
    TOTAL=$((TOTAL + 1))
    if eval "$test_cmd" >/dev/null 2>&1; then
        log_raw "  ${GREEN}[OK]${NC}    ${desc}"
        PASS=$((PASS + 1))
        return 0
    else
        log_raw "  ${RED}[FAIL]${NC}  ${desc}"
        [ -n "$fix_hint" ] && log_raw "          ${YELLOW}→ 修复:${NC} ${fix_hint}"
        FAIL=$((FAIL + 1))
        return 1
    fi
}

# 致命检查: 失败即致命
fatal_check() {
    local desc="$1"
    local test_cmd="$2"
    local fix_hint="${3:-}"
    TOTAL=$((TOTAL + 1))
    if eval "$test_cmd" >/dev/null 2>&1; then
        log_raw "  ${GREEN}[OK]${NC}    ${desc}"
        PASS=$((PASS + 1))
        return 0
    else
        log_raw "  ${RED}[FATAL]${NC} ${desc} — 系统核心功能不可用"
        [ -n "$fix_hint" ] && log_raw "          ${YELLOW}→ 修复:${NC} ${fix_hint}"
        FAIL=$((FAIL + 1))
        return 1
    fi
}

# 警告: 非致命但需关注
warn_check() {
    local desc="$1"
    local test_cmd="$2"
    local fix_hint="${3:-}"
    TOTAL=$((TOTAL + 1))
    if eval "$test_cmd" >/dev/null 2>&1; then
        log_raw "  ${GREEN}[OK]${NC}    ${desc}"
        PASS=$((PASS + 1))
        return 0
    else
        log_raw "  ${YELLOW}[WARN]${NC}  ${desc}"
        [ -n "$fix_hint" ] && log_raw "          ${YELLOW}→ 建议:${NC} ${fix_hint}"
        WARN=$((WARN + 1))
        return 1
    fi
}

# 信息行
info_line() { log_raw "  ${CYAN}→${NC} $*"; }
section_header() {
    log_raw ""
    log_raw "${BOLD}${CYAN}══════════════════════════════════════════════════${NC}"
    log_raw "${BOLD}${CYAN}  $*${NC}"
    log_raw "${BOLD}${CYAN}══════════════════════════════════════════════════${NC}"
}

# XOR 校验和计算 (bash 实现)
calc_cs() {
    local cmd="$1"
    local cs=0 i=0 len=${#cmd}
    while [ $i -lt $len ]; do
        cs=$(( cs ^ $(printf "%d" "'${cmd:$i:1}") ))
        i=$(( i + 1 ))
    done
    printf "%02x" $cs
}

# 发送串口命令 (带协议: CMD:ARGS:CS\n)
send_serial_cmd() {
    local cmd="$1"
    local cs
    cs=$(calc_cs "$cmd")
    local full="${cmd}:${cs}"
    echo -n "${full}" > "$SERIAL_DEV" 2>/dev/null || true
    echo "" > "$SERIAL_DEV" 2>/dev/null || true  # 换行符
    echo "$full"
}

# 从串口读取响应 (带超时)
read_serial_response() {
    local timeout_sec="${1:-2}"
    timeout "$timeout_sec" cat "$SERIAL_DEV" 2>/dev/null | tail -5 || true
}

# 清理函数
cleanup() {
    # 清理临时文件
    for f in "${TEMP_FILES[@]:-}"; do
        [ -f "$f" ] && rm -f "$f"
    done
    log_raw ""
    log_raw "${CYAN}══════════════════════════════════════════════════${NC}"
    log_raw "${CYAN}  诊断完成 (${TIMESTAMP})${NC}"
    log_raw "${CYAN}  完整报告: ${REPORT_FILE}${NC}"
    log_raw "${CYAN}══════════════════════════════════════════════════${NC}"
}
trap cleanup EXIT

# ============================================================
# 初始化
# ============================================================
mkdir -p "$LOG_DIR"

# 报告文件头
{
    echo "╔══════════════════════════════════════════════════════════╗"
    echo "║   DefectDetectionUI2 综合诊断报告                      ║"
    echo "║   时间: $(date '+%Y-%m-%d %H:%M:%S')                       ║"
    echo "║   主机: ${HOSTNAME_SHORT}                                      ║"
    echo "║   用户: $(whoami)                                          ║"
    echo "╚══════════════════════════════════════════════════════════╝"
    echo ""
} > "$REPORT_FILE"

log_raw ""
log_raw "${BOLD}${CYAN}╔══════════════════════════════════════════════════╗${NC}"
log_raw "${BOLD}${CYAN}║  DefectDetectionUI2 综合诊断 v3.0               ║${NC}"
log_raw "${BOLD}${CYAN}║  硬件: RK3588 + STM32F103C8T6                  ║${NC}"
log_raw "${BOLD}${CYAN}║  时间: $(date '+%Y-%m-%d %H:%M:%S')                       ║${NC}"
log_raw "${BOLD}${CYAN}╚══════════════════════════════════════════════════╝${NC}"

# ============================================================
# 1. 系统环境
# ============================================================
section_header "1. 系统环境信息"

# OS 信息
if [ -f /etc/os-release ]; then
    . /etc/os-release
    info_line "操作系统: ${PRETTY_NAME:-$NAME $VERSION}"
else
    info_line "操作系统: $(uname -o 2>/dev/null || echo 'unknown')"
fi

# 内核
info_line "内核版本: $(uname -r)"
info_line "系统架构: $(uname -m)"
info_line "运行时间: $(uptime 2>/dev/null | sed 's/.*up //' | sed 's/,.*//' || echo 'unknown')"

# CPU 信息
if [ -f /proc/cpuinfo ]; then
    CPU_MODEL=$(grep -m1 "model name\|Model" /proc/cpuinfo 2>/dev/null | cut -d: -f2 | xargs || echo "RK3588")
    CPU_CORES=$(grep -c processor /proc/cpuinfo 2>/dev/null || echo "8")
    info_line "CPU:     ${CPU_MODEL} (${CPU_CORES} 核)"
fi

# 温度 (如果可用)
for zone in /sys/class/thermal/thermal_zone*/temp; do
    [ -f "$zone" ] && {
        TEMP_MC=$(( $(cat "$zone" 2>/dev/null || echo 0) / 1000 ))
        ZTYPE=$(cat "$(dirname "$zone")/type" 2>/dev/null || echo "unknown")
        [ "$TEMP_MC" -gt 0 ] 2>/dev/null && info_line "温度 [${ZTYPE}]: ${TEMP_MC}°C"
    }
done 2>/dev/null || true

# 内存总量
if [ -f /proc/meminfo ]; then
    MEM_TOTAL=$(grep MemTotal /proc/meminfo 2>/dev/null | awk '{printf "%.1f GB", $2/1024/1024}')
    MEM_FREE=$(grep MemAvailable /proc/meminfo 2>/dev/null | awk '{printf "%.1f GB", $2/1024/1024}')
    info_line "内存总量: ${MEM_TOTAL}, 可用: ${MEM_FREE}"
fi

# 板卡信息 (device-tree)
if [ -f /proc/device-tree/model ]; then
    BOARD_MODEL=$(tr -d '\0' < /proc/device-tree/model 2>/dev/null || echo "unknown")
    info_line "板卡型号: ${BOARD_MODEL}"
fi

# ============================================================
# 2. NPU 状态
# ============================================================
section_header "2. NPU (RKNN) 状态"

fatal_check "NPU设备节点 /dev/dri/renderD129" \
    "test -e /dev/dri/renderD129" \
    "ls -la /dev/dri/renderD* && sudo dmesg | grep -i rknpu"

check "NPU设备权限 (可读写 /dev/dri/renderD129)" \
    "test -r /dev/dri/renderD129 -a -w /dev/dri/renderD129" \
    "sudo chmod 666 /dev/dri/renderD129 && sudo usermod -aG video $(whoami)"

check "RKNN Runtime librknnrt.so" \
    "ldconfig -p 2>/dev/null | grep -q librknnrt" \
    "sudo apt install rknn-runtime-dev"

check "NPU驱动内核日志" \
    "dmesg 2>/dev/null | grep -qi rknpu" \
    "NPU驱动可能未加载, 执行 sudo modprobe rknpu"

# NPU 负载信息 (RK3588 DRM NPU)
if [ -e /sys/class/devfreq/fdab0000.npu/load ]; then
    NPU_LOAD=$(cat /sys/class/devfreq/fdab0000.npu/load 2>/dev/null || echo "N/A")
    info_line "NPU 当前负载: ${NPU_LOAD}"
fi

# ============================================================
# 3. RGA 状态
# ============================================================
section_header "3. RGA 2D加速器"

check "RGA设备节点 /dev/rga" \
    "test -e /dev/rga" \
    "sudo modprobe rga && ls /dev/rga"

check "RGA设备权限 (可读写)" \
    "test -r /dev/rga -a -w /dev/rga" \
    "sudo chmod 666 /dev/rga"

check "librga.so 动态库" \
    "ldconfig -p 2>/dev/null | grep -q librga" \
    "sudo apt install librga-dev"

# RGA 版本
if ldconfig -p 2>/dev/null | grep -q librga; then
    RGA_PATH=$(ldconfig -p 2>/dev/null | grep librga.so | head -1 | awk '{print $NF}')
    info_line "librga 路径: ${RGA_PATH}"
fi

check "RGA驱动内核日志" \
    "dmesg 2>/dev/null | grep -qi rga" \
    "RGA驱动可能未加载, 执行 sudo modprobe rga"

# ============================================================
# 4. 摄像头设备
# ============================================================
section_header "4. 摄像头设备"

VIDEO_DEVICES=$(ls /dev/video* 2>/dev/null || true)
if [ -n "$VIDEO_DEVICES" ]; then
    VIDEO_COUNT=$(echo "$VIDEO_DEVICES" | wc -l)
    info_line "发现 ${VIDEO_COUNT} 个 V4L2 设备"

    for dev in /dev/video*; do
        [ -e "$dev" ] || continue
        DRV_NAME=$(v4l2-ctl -D -d "$dev" 2>/dev/null | grep "Driver name" | cut -d: -f2 | xargs || echo "unknown")
        CARD_TYPE=$(v4l2-ctl -D -d "$dev" 2>/dev/null | grep "Card type" | cut -d: -f2 | xargs || echo "unknown")
        CAPS=$(v4l2-ctl --list-formats -d "$dev" 2>/dev/null | head -5 | tr '\n' ' ' || echo "N/A")

        # 判断是否为 USB 摄像头 (通常 driver 为 uvcvideo)
        if echo "$DRV_NAME" | grep -qi "uvc"; then
            log_raw "  ${GREEN}[OK]${NC}    ${dev} → ${CARD_TYPE} (driver: ${DRV_NAME})"
            PASS=$((PASS + 1))
        else
            log_raw "  ${CYAN}[INFO]${NC}  ${dev} → ${CARD_TYPE} (driver: ${DRV_NAME})"
        fi
        TOTAL=$((TOTAL + 1))
    done
else
    log_raw "  ${RED}[FAIL]${NC}  无 V4L2 设备 (/dev/video*)"
    log_raw "          ${YELLOW}→ 修复:${NC} 检查USB摄像头连接, dmesg | grep uvc"
    FAIL=$((FAIL + 1))
    TOTAL=$((TOTAL + 1))
fi

# 额外检查 V4L2 工具可用性
check "v4l2-ctl 工具可用" \
    "which v4l2-ctl 2>/dev/null" \
    "sudo apt install v4l-utils"

# ============================================================
# 5. 串口检查
# ============================================================
section_header "5. 串口 /dev/ttyS4"

check "串口设备节点存在" \
    "test -e $SERIAL_DEV" \
    "检查RK3588 P26排针连接, dmesg | grep tty, ls /dev/ttyS* /dev/ttyUSB*"

if [ -e "$SERIAL_DEV" ]; then
    # 权限
    SERIAL_PERMS=$(ls -l "$SERIAL_DEV" 2>/dev/null | awk '{print $1, $3, $4}')
    info_line "串口权限: ${SERIAL_PERMS}"

    check "串口读写权限" \
        "test -r $SERIAL_DEV -a -w $SERIAL_DEV" \
        "sudo chmod 666 $SERIAL_DEV && sudo usermod -aG dialout $(whoami)"

    # 列出所有可用串口
    info_line "系统所有串口:"
    ls -l /dev/ttyS* /dev/ttyUSB* 2>/dev/null | while read -r line; do
        log_raw "           $line"
    done || true

    # STM32 通信测试: 波特率预配置
    if which stty >/dev/null 2>&1; then
        stty -F "$SERIAL_DEV" "$SERIAL_BAUD" cs8 -cstopb -parenb raw 2>/dev/null || true
        info_line "串口已配置: ${SERIAL_BAUD}/8N1"
    fi
else
    log_raw "  ${YELLOW}→${NC} 可用串口列表:"
    ls -l /dev/ttyS* /dev/ttyUSB* 2>/dev/null | while read -r line; do
        log_raw "           $line"
    done || log_raw "           (无)"
fi

# ============================================================
# 6. STM32 SELFTEST 自检
# ============================================================
section_header "6. STM32 SELFTEST 自检"

if [ -e "$SERIAL_DEV" ] && [ -w "$SERIAL_DEV" ]; then
    info_line "发送 SELFTEST 命令到 STM32..."

    # 清空缓冲区
    timeout 0.3 cat "$SERIAL_DEV" 2>/dev/null >/dev/null || true

    SENT_CMD=$(send_serial_cmd "SELFTEST")
    info_line "已发送: ${SENT_CMD}"

    # 等待响应 (STM32 处理 + 回复需要时间)
    sleep 0.8
    RESP=$(timeout 3 cat "$SERIAL_DEV" 2>/dev/null | grep -i "SELFTEST\|OK\|ERR\|PASS\|FAIL" | tail -3 || true)

    if [ -z "$RESP" ]; then
        log_raw "  ${RED}[FAIL]${NC}  STM32 SELFTEST 无响应"
        log_raw "          ${YELLOW}→ 修复:${NC}"
        log_raw "          1. 检查 TX/RX 交叉接线: RK3588 TX→STM32 PA10, RX←PA9"
        log_raw "          2. 检查 GND 共地"
        log_raw "          3. 检查 STM32 供电 (板载LED是否亮起)"
        log_raw "          4. 手动测试: echo 'SELFTEST' > ${SERIAL_DEV}"
        FAIL=$((FAIL + 1))
        TOTAL=$((TOTAL + 1))
    elif echo "$RESP" | grep -qi "OK\|PASS"; then
        log_raw "  ${GREEN}[OK]${NC}    STM32 自检通过"
        log_raw "          ${CYAN}响应:${NC} $(echo "$RESP" | head -1)"
        PASS=$((PASS + 1))
        TOTAL=$((TOTAL + 1))
    elif echo "$RESP" | grep -qi "ERR\|FAIL"; then
        log_raw "  ${RED}[FAIL]${NC}  STM32 自检返回错误"
        log_raw "          ${CYAN}响应:${NC} $(echo "$RESP" | head -1)"
        log_raw "          ${YELLOW}→ 修复:${NC} STM32 外设异常, 检查传感器/舵机/灯驱连接"
        FAIL=$((FAIL + 1))
        TOTAL=$((TOTAL + 1))
    else
        log_raw "  ${YELLOW}[WARN]${NC}  STM32 返回非预期内容: $(echo "$RESP" | head -1)"
        WARN=$((WARN + 1))
        TOTAL=$((TOTAL + 1))
    fi
else
    log_raw "  ${YELLOW}[SKIP]${NC} 串口不可用, 跳过 STM32 自检"
    SKIP=$((SKIP + 1))
    TOTAL=$((TOTAL + 1))
fi

# ============================================================
# 7. SENSOR:GET 查询 (BH1750 + 槽位)
# ============================================================
section_header "7. 传感器查询 (SENSOR:GET)"

if [ -e "$SERIAL_DEV" ] && [ -w "$SERIAL_DEV" ]; then
    info_line "发送 SENSOR:GET 命令..."

    # 清空缓冲区
    timeout 0.3 cat "$SERIAL_DEV" 2>/dev/null >/dev/null || true

    SENT_CMD=$(send_serial_cmd "SENSOR:GET")
    info_line "已发送: ${SENT_CMD}"

    sleep 0.8
    RESP=$(timeout 3 cat "$SERIAL_DEV" 2>/dev/null | grep -i "BH1750\|SENSOR\|LUX\|SLOT\|TCRT" | tail -5 || true)

    if [ -z "$RESP" ]; then
        log_raw "  ${YELLOW}[WARN]${NC}  SENSOR:GET 无响应"
        log_raw "          ${YELLOW}→ 建议:${NC}"
        log_raw "          1. 检查 BH1750 模块 I2C 连接 (STM32 PB6→SCL, PB7→SDA)"
        log_raw "          2. 检查 TCRT5000 模块连接 (STM32 PA0-PA3 ADC)"
        WARN=$((WARN + 1))
        TOTAL=$((TOTAL + 1))
    else
        log_raw "  ${GREEN}[OK]${NC}    传感器数据:"
        echo "$RESP" | while IFS= read -r line; do
            # 尝试解析 BH1750 lux 值
            if echo "$line" | grep -qi "BH1750\|LUX"; then
                LUX_VAL=$(echo "$line" | grep -oE '[0-9]+(\.[0-9]+)?' | head -1 || echo "?")
                log_raw "          BH1750 光照: ${LUX_VAL} lux"
            fi
            # 尝试解析槽位计数
            if echo "$line" | grep -qi "SLOT"; then
                SLOT_VAL=$(echo "$line" | grep -oE '[0-9]+' | head -1 || echo "?")
                log_raw "          槽位数量:   ${SLOT_VAL}"
            fi
            # 原始行
            log_raw "          [原始] ${line}"
        done
        PASS=$((PASS + 1))
        TOTAL=$((TOTAL + 1))
    fi
else
    log_raw "  ${YELLOW}[SKIP]${NC} 串口不可用, 跳过传感器查询"
    SKIP=$((SKIP + 1))
    TOTAL=$((TOTAL + 1))
fi

# ============================================================
# 8. Qt5 / OpenCV / RKNN 运行时库
# ============================================================
section_header "8. 运行时库检查"

log_raw "  ${CYAN}── Qt5 框架 ──${NC}"
check "libQt5Core.so" \
    "ldconfig -p 2>/dev/null | grep -q libQt5Core" \
    "sudo apt install libqt5core5a"

check "libQt5Sql.so (SQLite)" \
    "ldconfig -p 2>/dev/null | grep -q libQt5Sql" \
    "sudo apt install libqt5sql5-sqlite"

check "libQt5SerialPort.so" \
    "ldconfig -p 2>/dev/null | grep -q libQt5SerialPort" \
    "sudo apt install libqt5serialport5"

check "Qt5 SQLite 插件 (libqsqlite.so)" \
    "find /usr/lib /usr/lib/aarch64-linux-gnu -name 'libqsqlite.so' 2>/dev/null | grep -q ." \
    "sudo apt install libqt5sql5-sqlite"

check "libQt5Widgets.so" \
    "ldconfig -p 2>/dev/null | grep -q libQt5Widgets" \
    "sudo apt install libqt5widgets5"

check "libQt5Gui.so" \
    "ldconfig -p 2>/dev/null | grep -q 'libQt5Gui\.so'" \
    "sudo apt install libqt5gui5"

log_raw ""
log_raw "  ${CYAN}── OpenCV ──${NC}"
check "libopencv_core.so" \
    "ldconfig -p 2>/dev/null | grep -q libopencv_core" \
    "sudo apt install libopencv-dev"

check "libopencv_imgproc.so" \
    "ldconfig -p 2>/dev/null | grep -q libopencv_imgproc" \
    "sudo apt install libopencv-imgproc-dev"

check "libopencv_videoio.so" \
    "ldconfig -p 2>/dev/null | grep -q libopencv_videoio" \
    "sudo apt install libopencv-videoio-dev"

check "libopencv_highgui.so" \
    "ldconfig -p 2>/dev/null | grep -q libopencv_highgui" \
    "sudo apt install libopencv-highgui-dev"

log_raw ""
log_raw "  ${CYAN}── RKNN Runtime ──${NC}"
check "librknnrt.so 已注册" \
    "ldconfig -p 2>/dev/null | grep -q librknnrt" \
    "sudo apt install rknn-runtime-dev"

check "librknn_api.so 已注册" \
    "ldconfig -p 2>/dev/null | grep -q librknn_api" \
    "sudo apt install rknn-api"

log_raw ""
log_raw "  ${CYAN}── 其他依赖 ──${NC}"
check "libgpiod.so (GPIO控制)" \
    "ldconfig -p 2>/dev/null | grep -q libgpiod" \
    "sudo apt install libgpiod-dev"

check "libsqlite3.so" \
    "ldconfig -p 2>/dev/null | grep -q libsqlite3" \
    "sudo apt install libsqlite3-dev"

# ============================================================
# 9. systemd 服务状态
# ============================================================
section_header "9. systemd 服务状态"

if which systemctl >/dev/null 2>&1; then
    # 服务是否安装
    if systemctl list-unit-files 2>/dev/null | grep -q defect-detection; then
        log_raw "  ${GREEN}[OK]${NC}    defect-detection.service 已安装"
        PASS=$((PASS + 1))
    else
        log_raw "  ${YELLOW}[WARN]${NC}  defect-detection.service 未安装"
        log_raw "          ${YELLOW}→ 安装:${NC} sudo cp scripts/defect-detection.service /etc/systemd/system/ && sudo systemctl daemon-reload"
        WARN=$((WARN + 1))
    fi
    TOTAL=$((TOTAL + 1))

    # 服务运行状态
    if systemctl is-active --quiet defect-detection 2>/dev/null; then
        log_raw "  ${GREEN}[OK]${NC}    服务运行中 (active)"
        PASS=$((PASS + 1))

        # 显示服务详细信息
        SERVICE_STATUS=$(systemctl status defect-detection 2>/dev/null | head -6 || true)
        info_line "服务详情:"
        echo "$SERVICE_STATUS" | while read -r line; do
            log_raw "           $line"
        done
    else
        log_raw "  ${RED}[FAIL]${NC}  服务未运行"
        log_raw "          ${YELLOW}→ 修复:${NC}"
        log_raw "          sudo systemctl daemon-reload"
        log_raw "          sudo systemctl restart defect-detection"
        log_raw "          journalctl -u defect-detection -n 30  # 查看日志"
        FAIL=$((FAIL + 1))
    fi
    TOTAL=$((TOTAL + 1))

    # 服务启用状态 (开机自启)
    if systemctl is-enabled --quiet defect-detection 2>/dev/null; then
        log_raw "  ${GREEN}[OK]${NC}    开机自启已启用"
        PASS=$((PASS + 1))
    else
        log_raw "  ${YELLOW}[WARN]${NC}  开机自启未启用"
        log_raw "          ${YELLOW}→ 启用:${NC} sudo systemctl enable defect-detection"
        WARN=$((WARN + 1))
    fi
    TOTAL=$((TOTAL + 1))

    # 最近服务日志摘要
    if journalctl -u defect-detection --no-pager -n 5 2>/dev/null | grep -q .; then
        info_line "最近 5 行服务日志:"
        journalctl -u defect-detection --no-pager -n 5 2>/dev/null | while read -r line; do
            log_raw "           $line"
        done
    fi
else
    log_raw "  ${YELLOW}[SKIP]${NC} systemctl 不可用 (非 systemd 系统?)"
    SKIP=$((SKIP + 1))
    TOTAL=$((TOTAL + 1))
fi

# ============================================================
# 10. 磁盘空间与内存
# ============================================================
section_header "10. 磁盘空间与内存"

# 内存使用
log_raw "  ${CYAN}── 内存状态 ──${NC}"
if which free >/dev/null 2>&1; then
    free -h 2>/dev/null | while read -r line; do
        log_raw "  $line"
    done
fi

# 检查 OOM 历史
if dmesg 2>/dev/null | grep -qi "oom"; then
    log_raw "  ${RED}[FAIL]${NC}  检测到 OOM (内存溢出) 历史记录"
    log_raw "          ${YELLOW}→ 修复:${NC} dmesg | grep -i oom 查看详情, 考虑增加 swap"
    FAIL=$((FAIL + 1))
    TOTAL=$((TOTAL + 1))
else
    log_raw "  ${GREEN}[OK]${NC}    无 OOM 记录"
    PASS=$((PASS + 1))
    TOTAL=$((TOTAL + 1))
fi

# 进程内存 (如果运行中)
if pidof DefectDetectionUI2 >/dev/null 2>&1; then
    PID=$(pidof DefectDetectionUI2 | awk '{print $1}')
    RSS_KB=$(ps -p "$PID" -o rss= 2>/dev/null || echo "0")
    RSS_MB=$((RSS_KB / 1024))
    if [ "$RSS_MB" -gt 768 ]; then
        log_raw "  ${RED}[FAIL]${NC}  进程 RSS=${RSS_MB}MB 接近上限 (768MB)"
        FAIL=$((FAIL + 1))
    else
        log_raw "  ${GREEN}[OK]${NC}    进程 RSS=${RSS_MB}MB (PID=${PID})"
        PASS=$((PASS + 1))
    fi
    TOTAL=$((TOTAL + 1))
fi

# 磁盘空间
log_raw ""
log_raw "  ${CYAN}── 磁盘空间 ──${NC}"
if which df >/dev/null 2>&1; then
    df -h / /opt /opt/defect-detection 2>/dev/null | while read -r line; do
        log_raw "  $line"
    done
fi

# 关键分区可用空间检查
for mp in / /opt; do
    AVAIL_KB=$(df "$mp" 2>/dev/null | awk 'NR>1{print $4}' || echo "0")
    AVAIL_MB=$((AVAIL_KB / 1024))
    if [ "$AVAIL_KB" -gt 204800 ]; then  # >200MB
        log_raw "  ${GREEN}[OK]${NC}    ${mp} 可用: ${AVAIL_MB}MB"
        PASS=$((PASS + 1))
    elif [ "$AVAIL_KB" -gt 102400 ]; then  # >100MB
        log_raw "  ${YELLOW}[WARN]${NC}  ${mp} 可用: ${AVAIL_MB}MB (<200MB, 需关注)"
        WARN=$((WARN + 1))
    else
        log_raw "  ${RED}[FAIL]${NC}  ${mp} 可用仅: ${AVAIL_MB}MB (<100MB, 紧急)"
        log_raw "          ${YELLOW}→ 修复:${NC} 清理日志: bash scripts/log_rotate.sh; 删除旧截图: rm -rf /opt/defect-detection/defect_images/*.jpg"
        FAIL=$((FAIL + 1))
    fi
    TOTAL=$((TOTAL + 1))
done

# 日志目录大小
if [ -d "${DEPLOY_DIR}/logs" ]; then
    LOG_SIZE=$(du -sh "${DEPLOY_DIR}/logs" 2>/dev/null | cut -f1 || echo "N/A")
    info_line "日志目录大小: ${LOG_SIZE}"
fi

if [ -d "${DEPLOY_DIR}/defect_images" ]; then
    IMG_SIZE=$(du -sh "${DEPLOY_DIR}/defect_images" 2>/dev/null | cut -f1 || echo "N/A")
    IMG_COUNT=$(find "${DEPLOY_DIR}/defect_images" -type f 2>/dev/null | wc -l)
    info_line "截图目录: ${IMG_SIZE} (${IMG_COUNT} 个文件)"
fi

# ============================================================
# 11. GPIO 外设
# ============================================================
section_header "11. GPIO 外设"

check "GPIO芯片 /dev/gpiochip*" \
    "ls /dev/gpiochip* 2>/dev/null | grep -q ." \
    "检查内核 GPIO 驱动是否加载, ls /dev/gpio*"

for chip in /dev/gpiochip*; do
    [ -e "$chip" ] || continue
    if which gpioinfo >/dev/null 2>&1; then
        info_line "$chip: $(gpioinfo "$chip" 2>/dev/null | head -3 | tail -1 || echo 'N/A')"
    fi
done 2>/dev/null

# ============================================================
# 12. 部署文件完整性
# ============================================================
section_header "12. 部署文件完整性"

if [ -d "$DEPLOY_DIR" ]; then
    check "部署目录存在" "test -d $DEPLOY_DIR"

    check "可执行文件存在" \
        "test -f ${DEPLOY_DIR}/bin/DefectDetectionUI2" \
        "重新编译部署: sudo bash scripts/deploy_local.sh"

    check "配置文件存在" \
        "test -f ${DEPLOY_DIR}/config/system_config.ini" \
        "复制配置文件: cp config/system_config.ini ${DEPLOY_DIR}/config/"

    check "模型文件存在" \
        "ls ${DEPLOY_DIR}/model/*.rknn 2>/dev/null | grep -q ." \
        "复制模型文件: cp model/*.rknn ${DEPLOY_DIR}/model/"

    check "启动脚本存在" \
        "test -f ${DEPLOY_DIR}/start.sh" \
        "复制启动脚本: cp scripts/start.sh ${DEPLOY_DIR}/start.sh"
else
    log_raw "  ${RED}[FAIL]${NC}  部署目录 ${DEPLOY_DIR} 不存在"
    log_raw "          ${YELLOW}→ 修复:${NC} sudo bash scripts/deploy_local.sh"
    FAIL=$((FAIL + 1))
    TOTAL=$((TOTAL + 1))
fi

# ============================================================
# 13. 崩溃日志检查
# ============================================================
section_header "13. 崩溃日志检查"

CRASH_FILES=$(find "${DEPLOY_DIR}/logs" "${PROJECT_ROOT}/logs" -name "crash_*.log" -type f 2>/dev/null || true)
if [ -z "$CRASH_FILES" ]; then
    log_raw "  ${GREEN}[OK]${NC}    无崩溃日志"
    PASS=$((PASS + 1))
else
    CRASH_COUNT=$(echo "$CRASH_FILES" | wc -l)
    log_raw "  ${RED}[FAIL]${NC}  发现 ${CRASH_COUNT} 个崩溃日志:"
    echo "$CRASH_FILES" | while read -r f; do
        log_raw "          $f"
        # 显示崩溃日志的最后 3 行
        CRASH_TAIL=$(tail -3 "$f" 2>/dev/null | head -3 || echo "N/A")
        log_raw "          → $(echo "$CRASH_TAIL" | tr '\n' ' ')"
    done
    FAIL=$((FAIL + 1))
fi
TOTAL=$((TOTAL + 1))

# ============================================================
# 14. 网络状态
# ============================================================
section_header "14. 网络状态"

check "网络连通性 (lo)" \
    "ping -c 1 -W 1 127.0.0.1 2>/dev/null | grep -q '1 received'" \
    "检查网络栈: ip link show lo"

# 获取 IP
IP_ADDRS=$(ip -4 addr show 2>/dev/null | grep inet | grep -v 127.0.0.1 | awk '{print $2}' | head -3 || echo "N/A")
info_line "IP地址: ${IP_ADDRS}"

# ============================================================
# 汇总评分
# ============================================================
section_header "诊断汇总"

# 计算健康评分
if [ $TOTAL -gt 0 ]; then
    SCORE=$(( PASS * 100 / TOTAL ))
else
    SCORE=0
fi

# 评分等级
if [ $FAIL -eq 0 ] && [ $WARN -eq 0 ]; then
    GRADE="${GREEN}优秀 (ALL PASS)${NC}"
elif [ $FAIL -eq 0 ] && [ $WARN -le 3 ]; then
    GRADE="${GREEN}良好${NC}"
elif [ $FAIL -le 2 ]; then
    GRADE="${YELLOW}一般 (需关注)${NC}"
else
    GRADE="${RED}需要修复${NC}"
fi

log_raw ""
log_raw "┌──────────────────────────────────────────────────┐"
printf "  %-20s %s\n" "检查项总数:" "${TOTAL}" | tee -a "$REPORT_FILE"
printf "  %-20s %s\n" "通过 [OK]:" "${GREEN}${PASS}${NC}" | tee -a "$REPORT_FILE"
printf "  %-20s %s\n" "失败 [FAIL]:" "${RED}${FAIL}${NC}" | tee -a "$REPORT_FILE"
printf "  %-20s %s\n" "警告 [WARN]:" "${YELLOW}${WARN}${NC}" | tee -a "$REPORT_FILE"
printf "  %-20s %s\n" "跳过 [SKIP]:" "${SKIP}" | tee -a "$REPORT_FILE"
printf "  %-20s %s%%\n" "健康评分:" "${SCORE}" | tee -a "$REPORT_FILE"
printf "  %-20s %b\n" "等级:" "${GRADE}" | tee -a "$REPORT_FILE"
log_raw "└──────────────────────────────────────────────────┘"

# 异常汇总与修复建议
if [ $FAIL -gt 0 ] || [ $WARN -gt 0 ]; then
    section_header "异常项修复建议"

    cat << 'SUGGESTIONS' | tee -a "$REPORT_FILE"

  通用修复流程:
    1. NPU驱动缺失 → ls -la /dev/dri/renderD* && sudo dmesg | grep -i rknpu
    2. 串口不可用   → sudo chmod 666 /dev/ttyS4 && ls -l /dev/ttyS*
    3. 摄像头缺失   → 检查USB连接, dmesg | grep uvc, ls /dev/video*
    4. RGA不可用    → sudo modprobe rga, sudo apt install librga-dev
    5. 服务未运行   → sudo systemctl restart defect-detection
    6. 磁盘不足     → bash scripts/log_rotate.sh, rm -rf ...defect_images/*.jpg
    7. 依赖缺失     → sudo apt install qt5-default libopencv-dev ...
    8. STM32无响应  → 检查TX/RX/GND接线 + 115200波特率 + STM32供电

  详细日志请查看: $REPORT_FILE
SUGGESTIONS
fi

# ============================================================
# 最终状态 (退出码)
# ============================================================
echo "" | tee -a "$REPORT_FILE"

if [ $FAIL -gt 0 ]; then
    log_raw "${RED}诊断完成: 存在 ${FAIL} 项失败, 请修复后重新运行${NC}"
    exit 1
elif [ $WARN -gt 0 ]; then
    log_raw "${YELLOW}诊断完成: ${WARN} 项警告, 建议在比赛前处理${NC}"
    exit 0
else
    log_raw "${GREEN}诊断完成: 所有检查通过, 系统就绪!${NC}"
    exit 0
fi
