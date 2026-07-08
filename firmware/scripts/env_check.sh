#!/bin/bash
# ============================================================
# env_check.sh — 增强环境依赖检查 (新增: 硬件信息/串口/libgpiod芯片)
# 适配硬件: RK3588 ARM64 开发板本地编译
# 用法: bash scripts/env_check.sh
# 功能: 致命项(NPU)缺失→exit 2, 非致命项→exit 1, 全通过→exit 0
# 【优化P4】新增串口/摄像头/libgpiod芯片检查 + 系统信息 + 健康度评分
# 竞赛版本: DefectDetectionUI2 v2.0
# ============================================================
ERRORS=0; FATAL=0; PASS=0; TOTAL=0

RED='\033[0;31m'; GREEN='\033[0;32m'; YELLOW='\033[1;33m'; CYAN='\033[0;36m'; NC='\033[0m'

check() {
    local desc="$1"; shift; TOTAL=$((TOTAL+1))
    if "$@" >/dev/null 2>&1; then echo -e "  ${GREEN}[OK]${NC}    $desc"; PASS=$((PASS+1))
    else echo -e "  ${RED}[FAIL]${NC}  $desc"; ERRORS=$((ERRORS+1)); fi
}
fatal_check() {
    local desc="$1"; shift; TOTAL=$((TOTAL+1))
    if "$@" >/dev/null 2>&1; then echo -e "  ${GREEN}[OK]${NC}    $desc"; PASS=$((PASS+1))
    else echo -e "  ${RED}[FATAL]${NC} $desc — 程序无法正常运行"; FATAL=$((FATAL+1)); fi
}
info_line() { echo -e "  ${CYAN}→${NC} $*"; }

echo ""; echo -e "${CYAN}╔══════════════════════════════════════╗${NC}"
echo -e "${CYAN}║   DefectDetectionUI2 环境自检 v2.0   ║${NC}"
echo -e "${CYAN}╚══════════════════════════════════════╝${NC}"; echo ""

# ===== 系统信息 =====
echo -e "${YELLOW}─── 系统信息 ───${NC}"
info_line "主机名: $(hostname 2>/dev/null || echo unknown)"
info_line "内核:   $(uname -r 2>/dev/null || echo unknown)"
info_line "架构:   $(uname -m 2>/dev/null || echo unknown)"
if [ -f /proc/cpuinfo ]; then
    CPU_MODEL=$(grep -m1 "model name\|Model" /proc/cpuinfo 2>/dev/null | cut -d: -f2 | xargs || echo "RK3588")
    CPU_CORES=$(grep -c processor /proc/cpuinfo 2>/dev/null || echo "8")
    info_line "CPU:    ${CPU_MODEL} (${CPU_CORES}核)"
fi
if [ -f /proc/meminfo ]; then
    MEM_TOTAL=$(grep MemTotal /proc/meminfo 2>/dev/null | awk '{printf "%.1f GB", $2/1024/1024}')
    info_line "内存:   ${MEM_TOTAL}"
fi
echo ""

# ===== NPU =====
echo -e "${YELLOW}─── NPU (RKNN) ───${NC}"
fatal_check "NPU设备节点 /dev/dri/renderD129"  test -e /dev/dri/renderD129
check      "RKNN Runtime librknnrt.so"         ldconfig -p 2>/dev/null | grep -q librknnrt
fatal_check "NPU驱动已加载"                    bash -c 'dmesg 2>/dev/null | grep -qi rknpu'
check      "NPU设备权限 (可读写)"              test -r /dev/dri/renderD129 -a -w /dev/dri/renderD129

# ===== RGA =====
echo -e "${YELLOW}─── RGA 2D加速器 ───${NC}"
check      "RGA设备节点 /dev/rga"              test -e /dev/rga
check      "librga.so 动态库"                  ldconfig -p 2>/dev/null | grep -q librga
check      "RGA设备权限 (可读写)"              test -r /dev/rga -a -w /dev/rga

# ===== Qt5 =====
echo -e "${YELLOW}─── Qt5 框架 ───${NC}"
check      "libQt5Core.so"                     ldconfig -p 2>/dev/null | grep -q libQt5Core
check      "libQt5Sql.so (SQLite)"             ldconfig -p 2>/dev/null | grep -q libQt5Sql
check      "libQt5SerialPort.so"               ldconfig -p 2>/dev/null | grep -q libQt5SerialPort
check      "Qt SQLite插件"                     find /usr/lib -name "libqsqlite.so" 2>/dev/null | grep -q .

# ===== OpenCV =====
echo -e "${YELLOW}─── OpenCV ───${NC}"
check      "libopencv_core.so"                 ldconfig -p 2>/dev/null | grep -q libopencv_core
check      "libopencv_imgproc.so"              ldconfig -p 2>/dev/null | grep -q libopencv_imgproc
check      "libopencv_videoio.so"              ldconfig -p 2>/dev/null | grep -q libopencv_videoio

# ===== GPIO/串口 =====
echo -e "${YELLOW}─── 外设通信 ───${NC}"
check      "libgpiod.so"                       bash -c 'ldconfig -p 2>/dev/null | grep -q libgpiod'
check      "gpiochip设备存在"                  ls /dev/gpiochip* 2>/dev/null | grep -q .
check      "串口设备 /dev/ttyS4"               test -e /dev/ttyS4

# ===== 摄像头 =====
echo -e "${YELLOW}─── 摄像头 ───${NC}"
check      "V4L2设备存在"                      ls /dev/video* 2>/dev/null | grep -q .
# 尝试列出实际摄像头
for dev in /dev/video*; do
    [ -e "$dev" ] && info_line "$dev: $(v4l2-ctl -D -d "$dev" 2>/dev/null | grep 'Driver name\|Card type' | xargs || echo 'V4L2设备')"
done 2>/dev/null

# ===== 存储 =====
echo -e "${YELLOW}─── 存储 ───${NC}"
check      "可用磁盘 >100MB (/opt)"            bash -c 'AVAIL=$(df /opt 2>/dev/null | awk "NR>1{print \$4}"); [ "${AVAIL:-0}" -gt 100000 ]'
check      "/opt 目录可写"                     test -w /opt
check      "部署目录存在"                      test -d /opt/defect-detection

# ===== 显示 =====
echo -e "${YELLOW}─── 显示 ───${NC}"
check      "DRM设备 /dev/dri/card0"            test -e /dev/dri/card0
check      "Framebuffer /dev/fb0"              test -e /dev/fb0

# ===== systemd服务 =====
echo -e "${YELLOW}─── 系统服务 ───${NC}"
check      "defect-detection.service已安装"    systemctl list-unit-files 2>/dev/null | grep -q defect-detection

# ===== 【P2-11修复】STM32 硬件自检 =====
echo -e "${YELLOW}─── STM32 硬件自检 ───${NC}"
SERIAL_DEV="/dev/ttyS4"
if [ -e "$SERIAL_DEV" ] && [ -w "$SERIAL_DEV" ]; then
    # XOR校验和计算函数(bash版)
    calc_cs() {
        local cmd="$1" cs=0 i=0 len=${#cmd}
        while [ $i -lt $len ]; do
            cs=$(( cs ^ $(printf "%d" "'${cmd:$i:1}") ))
            i=$(( i + 1 ))
        done
        printf "%02x" $cs
    }
    # 发送命令函数
    send_cmd() {
        local cmd="$1" cs=$(calc_cs "$cmd")
        echo -n "${cmd}:${cs}" > "$SERIAL_DEV" 2>/dev/null
        echo "" > "$SERIAL_DEV" 2>/dev/null
    }
    # 自检: 发送SELFTEST, 等待响应
    send_cmd "SELFTEST"
    # 短等待响应
    sleep 0.5
    RESP=$(timeout 2 cat "$SERIAL_DEV" 2>/dev/null | grep "SELFTEST" | tail -1 || true)
    if echo "$RESP" | grep -q "OK"; then
        echo -e "  ${GREEN}[OK]${NC}    STM32自检通过: $RESP"
        PASS=$((PASS+1)); TOTAL=$((TOTAL+1))
    elif echo "$RESP" | grep -q "ERR"; then
        echo -e "  ${RED}[FAIL]${NC}  STM32自检失败: $RESP"
        ERRORS=$((ERRORS+1)); TOTAL=$((TOTAL+1))
    else
        echo -e "  ${YELLOW}[WARN]${NC} STM32自检无响应 (串口存在但STM32未就绪)"
        ERRORS=$((ERRORS+1)); TOTAL=$((TOTAL+1))
    fi
else
    echo -e "  ${YELLOW}[SKIP]${NC} STM32串口不可用, 跳过硬件自检"
fi

# ===== 评分与汇总 =====
SCORE=0; [ $TOTAL -gt 0 ] && SCORE=$(( PASS * 100 / TOTAL ))
echo ""; echo -e "${CYAN}══════════════════════════════════════${NC}"
echo -e "  检查项: ${TOTAL}  |  通过: ${GREEN}${PASS}${NC}  |  失败: ${RED}${ERRORS}${NC}  |  致命: ${RED}${FATAL}${NC}"
echo -e "  健康度: ${SCORE}%"
echo -e "${CYAN}══════════════════════════════════════${NC}"

# 异常汇总
if [ $FATAL -gt 0 ] || [ $ERRORS -gt 0 ]; then
    echo ""; echo -e "${RED}═══ 异常项修复建议 ═══${NC}"
    echo "  NPU驱动缺失 → ls -la /dev/dri/renderD* && sudo dmesg | grep -i rknpu"
    echo "  串口不可用   → sudo chmod 666 /dev/ttyS4 && ls -l /dev/ttyS*"
    echo "  摄像头缺失   → 检查USB连接 && ls /dev/video*"
    echo "  GPIO芯片缺失 → sudo apt install libgpiod-dev"
    echo "  依赖缺失     → sudo apt install qt5-default libopencv-dev ..."
fi

if [ $FATAL -gt 0 ]; then exit 2; fi
if [ $ERRORS -gt 0 ]; then exit 1; fi
echo -e "${GREEN}✅ 所有检查通过，环境就绪！${NC}"; exit 0
