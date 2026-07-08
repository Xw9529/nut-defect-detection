#!/bin/bash
# ============================================================
# grab_logs.sh — 日志收集打包脚本 v2.0
# 适配硬件: RK3588 ARM64 + STM32F103C8T6
# 用法: bash scripts/grab_logs.sh
# 功能:
#   1. 收集 journalctl -u defect-detection (最近 200 行)
#   2. 收集 dmesg (最近 100 行)
#   3. 收集设备节点列表 (/dev/dri/renderD129, /dev/dri/renderD*, /dev/rga, /dev/ttyS*, /dev/video*, /dev/gpiochip*)
#   4. 收集 systemctl status defect-detection
#   5. 收集 free -h, df -h
#   6. 收集 /proc/device-tree/model (板卡信息)
#   7. 收集 /opt/defect-detection/logs/ 目录列表及内容
#   8. 收集 crash_*.log 文件内容
#   9. 打包为: logs/diag_$(hostname)_$(date +%Y%m%d_%H%M%S).tar.gz
#  10. 打印收集摘要
# 竞赛版本: DefectDetectionUI2 v2.0
# ============================================================
set -euo pipefail

# ---- 配置 ----
DEPLOY_DIR="${DEPLOY_DIR:-/opt/defect-detection}"
PROJECT_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
LOG_DIR="${PROJECT_ROOT}/logs"
HOSTNAME_SHORT=$(hostname 2>/dev/null || echo "unknown")
TIMESTAMP=$(date +%Y%m%d_%H%M%S)
OUTPUT_TARBALL="${LOG_DIR}/diag_${HOSTNAME_SHORT}_${TIMESTAMP}.tar.gz"

# 临时工作目录
WORK_DIR=$(mktemp -d "/tmp/grab_logs_${TIMESTAMP}.XXXXXX")
trap 'rm -rf "$WORK_DIR"' EXIT

# ---- 颜色 ----
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
CYAN='\033[0;36m'
NC='\033[0m'

ok()   { echo -e "  ${GREEN}[COLLECT]${NC} $*"; }
warn() { echo -e "  ${YELLOW}[WARN]${NC}    $*"; }
fail() { echo -e "  ${RED}[FAIL]${NC}    $*"; }
info() { echo -e "  ${CYAN}→${NC} $*"; }

echo ""
echo -e "${CYAN}╔══════════════════════════════════════╗${NC}"
echo -e "${CYAN}║  DefectDetectionUI2 日志收集 v2.0   ║${NC}"
echo -e "${CYAN}║  时间: $(date '+%Y-%m-%d %H:%M:%S')             ║${NC}"
echo -e "${CYAN}╚══════════════════════════════════════╝${NC}"
echo ""

mkdir -p "$LOG_DIR"

# 子目录用于分类存放
mkdir -p "${WORK_DIR}/system"
mkdir -p "${WORK_DIR}/devices"
mkdir -p "${WORK_DIR}/service"
mkdir -p "${WORK_DIR}/logs"

COLLECT_COUNT=0
FAIL_COUNT=0

# ============================================================
# 1. journalctl -u defect-detection (最近 200 行)
# ============================================================
info "收集 journalctl 服务日志 (最近 200 行)..."
if which journalctl >/dev/null 2>&1; then
    if journalctl -u defect-detection --no-pager -n 200 2>/dev/null > "${WORK_DIR}/service/journalctl_defect-detection.log"; then
        LINE_COUNT=$(wc -l < "${WORK_DIR}/service/journalctl_defect-detection.log" 2>/dev/null || echo 0)
        ok "journalctl: ${LINE_COUNT} 行"
        COLLECT_COUNT=$((COLLECT_COUNT + 1))
    else
        fail "journalctl 收集失败 (服务可能无日志)"
        FAIL_COUNT=$((FAIL_COUNT + 1))
    fi
else
    warn "journalctl 不可用, 跳过"
fi

# 额外: 收集所有 kernel 消息
if which journalctl >/dev/null 2>&1; then
    journalctl -k --no-pager -n 50 2>/dev/null > "${WORK_DIR}/system/journalctl_kernel.log" || true
    ok "journalctl -k: $(wc -l < "${WORK_DIR}/system/journalctl_kernel.log" 2>/dev/null || echo 0) 行"
fi

# ============================================================
# 2. dmesg (最近 100 行)
# ============================================================
info "收集 dmesg 内核日志 (最近 100 行)..."
if dmesg 2>/dev/null | tail -100 > "${WORK_DIR}/system/dmesg_tail100.log"; then
    LINE_COUNT=$(wc -l < "${WORK_DIR}/system/dmesg_tail100.log" 2>/dev/null || echo 0)
    ok "dmesg: ${LINE_COUNT} 行"
    COLLECT_COUNT=$((COLLECT_COUNT + 1))
else
    fail "dmesg 收集失败 (可能需要 sudo)"
    FAIL_COUNT=$((FAIL_COUNT + 1))
fi

# 额外: dmesg 中 grep 关键硬件
dmesg 2>/dev/null | grep -iE "rknpu|rga|uvc|tty|gpio|stm32|i2c|spi|pwm" > "${WORK_DIR}/system/dmesg_hardware_grep.log" 2>/dev/null || true
HW_LINES=$(wc -l < "${WORK_DIR}/system/dmesg_hardware_grep.log" 2>/dev/null || echo 0)
ok "dmesg 硬件相关行: ${HW_LINES} 行"

# ============================================================
# 3. 设备节点列表
# ============================================================
info "收集设备节点信息..."
{
    echo "=== 设备节点检查 ==="
    echo "时间: $(date '+%Y-%m-%d %H:%M:%S')"
    echo "主机: ${HOSTNAME_SHORT}"
    echo ""
    echo "--- /dev/dri/renderD129 ---"
    ls -la /dev/dri/renderD129 2>/dev/null || echo "(不存在)"
    echo ""
    echo "--- /dev/dri/renderD* ---"
    ls -la /dev/dri/renderD* 2>/dev/null || echo "(不存在)"
    echo ""
    echo "--- /dev/rga ---"
    ls -la /dev/rga 2>/dev/null || echo "(不存在)"
    echo ""
    echo "--- /dev/ttyS* ---"
    ls -la /dev/ttyS* 2>/dev/null || echo "(不存在)"
    echo ""
    echo "--- /dev/ttyUSB* ---"
    ls -la /dev/ttyUSB* 2>/dev/null || echo "(不存在)"
    echo ""
    echo "--- /dev/video* ---"
    ls -la /dev/video* 2>/dev/null || echo "(不存在)"
    echo ""
    echo "--- /dev/gpiochip* ---"
    ls -la /dev/gpiochip* 2>/dev/null || echo "(不存在)"
    echo ""
    echo "--- /dev/fb0 ---"
    ls -la /dev/fb0 2>/dev/null || echo "(不存在)"
    echo ""
    echo "--- /dev/i2c* ---"
    ls -la /dev/i2c* 2>/dev/null || echo "(不存在)"
    echo ""
    echo "--- /dev/spi* ---"
    ls -la /dev/spidev* 2>/dev/null || echo "(不存在)"
} > "${WORK_DIR}/devices/device_nodes.log" 2>/dev/null
ok "设备节点清单已收集"
COLLECT_COUNT=$((COLLECT_COUNT + 1))

# 附加: v4l2-ctl 设备详情
if which v4l2-ctl >/dev/null 2>&1; then
    {
        echo "=== V4L2 设备详情 ==="
        for dev in /dev/video*; do
            [ -e "$dev" ] || continue
            echo ""
            echo ">>> $dev"
            v4l2-ctl -D -d "$dev" 2>/dev/null || echo "(无法读取)"
            v4l2-ctl --list-formats -d "$dev" 2>/dev/null || echo "(无格式信息)"
        done
    } > "${WORK_DIR}/devices/v4l2_details.log" 2>/dev/null
    ok "V4L2 设备详情已收集"
fi

# ============================================================
# 4. systemctl status defect-detection
# ============================================================
info "收集 systemctl 服务状态..."
if which systemctl >/dev/null 2>&1; then
    {
        echo "=== defect-detection 服务状态 ==="
        systemctl status defect-detection 2>/dev/null || echo "(服务未找到或未运行)"
        echo ""
        echo "=== 服务文件列表 ==="
        systemctl list-unit-files 2>/dev/null | grep defect-detection || echo "(未安装)"
        echo ""
        echo "=== 服务是否启用 ==="
        systemctl is-enabled defect-detection 2>/dev/null || echo "(未启用或不存在)"
        echo ""
        echo "=== 服务是否运行 ==="
        systemctl is-active defect-detection 2>/dev/null || echo "(未运行)"
    } > "${WORK_DIR}/service/systemctl_status.log" 2>/dev/null
    ok "systemctl status 已收集"
    COLLECT_COUNT=$((COLLECT_COUNT + 1))
else
    warn "systemctl 不可用, 跳过"
fi

# ============================================================
# 5. free -h, df -h
# ============================================================
info "收集内存和磁盘信息..."
{
    echo "=== 内存使用 (free -h) ==="
    free -h 2>/dev/null || echo "(命令不可用)"
    echo ""
    echo "=== 磁盘使用 (df -h) ==="
    df -h 2>/dev/null || echo "(命令不可用)"
    echo ""
    echo "=== /proc/meminfo ==="
    cat /proc/meminfo 2>/dev/null | head -30 || echo "(不可读)"
    echo ""
    echo "=== swap 状态 ==="
    swapon --show 2>/dev/null || echo "(无 swap)"
    echo ""
    echo "=== 部署目录磁盘使用 ==="
    du -sh /opt/defect-detection/* 2>/dev/null || echo "(部署目录不存在)"
} > "${WORK_DIR}/system/memory_disk.log" 2>/dev/null
ok "内存/磁盘信息已收集"
COLLECT_COUNT=$((COLLECT_COUNT + 1))

# ============================================================
# 6. /proc/device-tree/model (板卡信息)
# ============================================================
info "收集板卡信息..."
{
    echo "=== 板卡型号 ==="
    if [ -f /proc/device-tree/model ]; then
        tr -d '\0' < /proc/device-tree/model 2>/dev/null || echo "(无法读取)"
    else
        echo "/proc/device-tree/model 不存在"
    fi
    echo ""
    echo "=== /proc/cpuinfo (摘要) ==="
    grep -m1 "model name\|Model" /proc/cpuinfo 2>/dev/null || echo "RK3588 (无model name字段)"
    echo "核心数: $(grep -c processor /proc/cpuinfo 2>/dev/null || echo '?')"
    echo ""
    echo "=== /etc/os-release ==="
    cat /etc/os-release 2>/dev/null || echo "(不存在)"
    echo ""
    echo "=== 内核版本 ==="
    uname -a 2>/dev/null || echo "(未知)"
    echo ""
    echo "=== 系统运行时间 ==="
    uptime 2>/dev/null || echo "(未知)"
} > "${WORK_DIR}/system/board_info.log" 2>/dev/null
ok "板卡信息已收集"
COLLECT_COUNT=$((COLLECT_COUNT + 1))

# ============================================================
# 7. /opt/defect-detection/logs/ 目录列表 + 内容
# 以及项目本地 logs/ 目录
# ============================================================
info "收集日志目录..."
for LOGDIR in "${DEPLOY_DIR}/logs" "${PROJECT_ROOT}/logs"; do
    if [ -d "$LOGDIR" ]; then
        DIRNAME=$(basename "$(dirname "$LOGDIR")" 2>/dev/null || echo "project")
        if [ "$LOGDIR" = "${PROJECT_ROOT}/logs" ]; then
            DIRNAME="project"
        fi
        {
            echo "=== ${LOGDIR} 目录列表 ==="
            ls -la "$LOGDIR" 2>/dev/null || echo "(无法列出)"
            echo ""
            echo "=== ${LOGDIR} 目录大小 ==="
            du -sh "$LOGDIR" 2>/dev/null || echo "(无法统计)"
            echo ""
            # 收集日志目录中所有 .log 文件 (跳过二进制/大文件)
            echo "=== 日志文件内容 ==="
            for logf in "$LOGDIR"/*.log; do
                [ -f "$logf" ] || continue
                FSIZE=$(stat -c%s "$logf" 2>/dev/null || echo 999999)
                if [ "$FSIZE" -lt 1048576 ]; then  # <1MB
                    echo ""
                    echo ">>> $(basename "$logf") ($(du -h "$logf" 2>/dev/null | cut -f1 || echo '?'))"
                    cat "$logf" 2>/dev/null || echo "(无法读取)"
                else
                    echo ""
                    echo ">>> $(basename "$logf") (文件过大 ${FSIZE} 字节, 仅尾部100行)"
                    tail -100 "$logf" 2>/dev/null || echo "(无法读取)"
                fi
            done
        } > "${WORK_DIR}/logs/logs_${DIRNAME}.log" 2>/dev/null
        ok "日志目录 ${LOGDIR} 已收集"
        COLLECT_COUNT=$((COLLECT_COUNT + 1))
    else
        warn "日志目录 ${LOGDIR} 不存在, 跳过"
    fi
done

# ============================================================
# 8. crash_*.log 文件内容
# ============================================================
info "收集崩溃日志..."
CRASH_FILES=$(find "${DEPLOY_DIR}/logs" "${PROJECT_ROOT}/logs" -name "crash_*.log" -type f 2>/dev/null || true)
if [ -n "$CRASH_FILES" ]; then
    {
        echo "=== 崩溃日志汇总 ==="
        echo "发现 $(echo "$CRASH_FILES" | wc -l) 个崩溃日志"
        echo ""
        for cf in $CRASH_FILES; do
            echo "=============================="
            echo "文件: $cf"
            echo "大小: $(du -h "$cf" 2>/dev/null | cut -f1 || echo '?')"
            echo "时间: $(stat -c '%y' "$cf" 2>/dev/null || echo '?')"
            echo "=============================="
            cat "$cf" 2>/dev/null || echo "(无法读取)"
            echo ""
        done
    } > "${WORK_DIR}/logs/crash_logs_all.log" 2>/dev/null
    CRASH_COUNT=$(echo "$CRASH_FILES" | wc -l)
    ok "崩溃日志: ${CRASH_COUNT} 个文件已收集"
    COLLECT_COUNT=$((COLLECT_COUNT + 1))
else
    warn "无崩溃日志文件"
fi

# ============================================================
# 附加收集: 配置文件、进程信息等
# ============================================================
info "收集附加信息..."

# 配置文件 (不含敏感信息)
if [ -f "${DEPLOY_DIR}/config/system_config.ini" ]; then
    cp "${DEPLOY_DIR}/config/system_config.ini" "${WORK_DIR}/service/system_config.ini" 2>/dev/null || true
    ok "配置文件已收集"
fi

# 进程列表
{
    echo "=== 进程列表 (ps aux) ==="
    ps aux 2>/dev/null | head -50 || echo "(ps 不可用)"
    echo ""
    echo "=== DefectDetectionUI2 进程 ==="
    ps aux 2>/dev/null | grep -i DefectDetectionUI2 | grep -v grep || echo "(进程未运行)"
} > "${WORK_DIR}/system/process_list.log" 2>/dev/null

# 网络连接
{
    echo "=== 网络监听端口 ==="
    ss -tlnp 2>/dev/null || netstat -tlnp 2>/dev/null || echo "(ss/netstat 不可用)"
} > "${WORK_DIR}/system/network_ports.log" 2>/dev/null

# lsmod
{
    echo "=== 已加载内核模块 ==="
    lsmod 2>/dev/null | head -30 || echo "(lsmod 不可用)"
} > "${WORK_DIR}/system/lsmod.log" 2>/dev/null

ok "附加信息已收集"

# ============================================================
# 9. 打包
# ============================================================
info "打包收集结果..."

# 生成 README 文件
{
    echo "═══════════════════════════════════════════════════"
    echo "  DefectDetectionUI2 诊断包"
    echo "  主机: ${HOSTNAME_SHORT}"
    echo "  时间: $(date '+%Y-%m-%d %H:%M:%S')"
    echo "  生成脚本: scripts/grab_logs.sh v2.0"
    echo "═══════════════════════════════════════════════════"
    echo ""
    echo "目录结构:"
    echo "  system/     - 系统信息 (dmesg, 内存, 磁盘, 板卡)"
    echo "  devices/    - 设备节点 (NPU, RGA, 串口, 摄像头, GPIO)"
    echo "  service/    - 服务状态 (systemctl, 配置)"
    echo "  logs/       - 日志文件 (部署日志 + 项目日志 + 崩溃日志)"
    echo ""
    echo "收集摘要:"
    echo "  成功收集: ${COLLECT_COUNT} 项"
    echo "  失败/跳过: ${FAIL_COUNT} 项"
    echo ""
    echo "用法:"
    echo "  tar xzf $(basename "$OUTPUT_TARBALL")"
    echo "  cd diag_${HOSTNAME_SHORT}_${TIMESTAMP}/"
    echo "  ls -R"
} > "${WORK_DIR}/README.txt"

# [修复P1] 移除 set -e 对 grep 返回码的影响，确保 grep 无匹配时不中断
set +e
cd "${WORK_DIR%/*}" 2>/dev/null || cd /tmp
tar -czf "$OUTPUT_TARBALL" -C "$(dirname "$WORK_DIR")" "$(basename "$WORK_DIR")" 2>/dev/null
TAR_EXIT=$?
set -e

if [ $TAR_EXIT -eq 0 ] && [ -f "$OUTPUT_TARBALL" ]; then
    TAR_SIZE=$(du -h "$OUTPUT_TARBALL" 2>/dev/null | cut -f1 || echo "?")
    ok "打包完成: ${OUTPUT_TARBALL} (${TAR_SIZE})"
else
    fail "打包失败"
    exit 1
fi

# ============================================================
# 10. 摘要
# ============================================================
echo ""
echo -e "${CYAN}══════════════════════════════════════════════════${NC}"
echo -e "${CYAN}  日志收集完成${NC}"
echo -e "${CYAN}══════════════════════════════════════════════════${NC}"
echo ""
echo -e "  输出文件: ${GREEN}${OUTPUT_TARBALL}${NC}"
echo -e "  文件大小: ${TAR_SIZE:-?}"
echo -e "  成功收集: ${GREEN}${COLLECT_COUNT}${NC} 项"
if [ $FAIL_COUNT -gt 0 ]; then
    echo -e "  失败/跳过: ${YELLOW}${FAIL_COUNT}${NC} 项"
fi
echo ""
echo -e "  ${CYAN}收集内容:${NC}"
echo "    - 服务日志 (journalctl -u defect-detection)"
echo "    - 内核日志 (dmesg)"
echo "    - 设备节点 (/dev/dri/renderD129, /dev/rga, /dev/video*, /dev/ttyS*, ...)"
echo "    - 服务状态 (systemctl status)"
echo "    - 内存/磁盘 (free -h, df -h)"
echo "    - 板卡信息 (/proc/device-tree/model)"
echo "    - 日志文件 (部署日志 + 项目日志)"
echo "    - 崩溃日志 (crash_*.log)"
echo "    - 配置文件 (system_config.ini)"
echo "    - 进程列表 (ps aux)"
echo "    - 内核模块 (lsmod)"
echo ""
echo -e "  ${CYAN}使用方法:${NC}"
echo "    tar xzf $(basename "$OUTPUT_TARBALL")"
echo ""
echo -e "${GREEN}日志收集成功!${NC}"
exit 0
