#!/bin/bash
# ============================================================
# quick_check.sh — 赛前30秒快速自检 (6项核心检查)
# 用法: bash scripts/quick_check.sh
# 输出: 彩色 PASS/FAIL, 全部通过 → exit 0
# 竞赛版本: DefectDetectionUI2 v2.1
# ============================================================
set +e

RED='\033[0;31m'; GREEN='\033[0;32m'; YELLOW='\033[1;33m'; CYAN='\033[0;36m'; NC='\033[0m'
PASS=0; FAIL=0; TOTAL=0

check() {
    local desc="$1"; shift; TOTAL=$((TOTAL+1))
    if "$@" >/dev/null 2>&1; then
        echo -e "  ${GREEN}[PASS]${NC} $desc"; PASS=$((PASS+1))
    else
        echo -e "  ${RED}[FAIL]${NC} $desc"; FAIL=$((FAIL+1))
    fi
}

echo ""
echo -e "${CYAN}╔══════════════════════════════════════╗${NC}"
echo -e "${CYAN}║   赛前30秒快速自检 (v2.1)            ║${NC}"
echo -e "${CYAN}╚══════════════════════════════════════╝${NC}"
echo ""

# ==== 1. NPU 驱动 (致命) ====
echo -e "${YELLOW}[1/6] NPU 驱动状态${NC}"
if [ -e /dev/dri/renderD129 ]; then
    echo -e "  ${GREEN}[PASS]${NC} NPU设备已就绪 (/dev/dri/renderD129)"
    PASS=$((PASS+1))
else
    echo -e "  ${RED}[FAIL]${NC} NPU设备不存在 — AI推理不可用!"
    echo "    排查: ls -la /dev/dri/renderD*"
    echo "    排查: sudo dmesg | grep -i rknpu"
    FAIL=$((FAIL+1))
fi
TOTAL=$((TOTAL+1))

# ==== 2. 串口通信 (致命) ====
echo -e "${YELLOW}[2/6] STM32 串口通信${NC}"
SERIAL="/dev/ttyS4"
if [ -e "$SERIAL" ] && [ -r "$SERIAL" ] && [ -w "$SERIAL" ]; then
    # 快速发送SELFTEST并检查响应
    calc_cs() { local cmd="$1" cs=0 i=0 len=${#cmd}
        while [ $i -lt $len ]; do cs=$(( cs ^ $(printf "%d" "'${cmd:$i:1}") )); i=$((i+1)); done
        printf "%02x" $cs; }
    CS=$(calc_cs "SELFTEST")
    echo -n "SELFTEST:${CS}" > "$SERIAL" 2>/dev/null
    echo "" > "$SERIAL" 2>/dev/null
    RESP=$(timeout 2 cat "$SERIAL" 2>/dev/null | grep -o "SELFTEST:OK" | tail -1 || true)
    if echo "$RESP" | grep -q "OK"; then
        echo -e "  ${GREEN}[PASS]${NC} STM32 通信正常 (自检通过)"
        PASS=$((PASS+1))
    else
        echo -e "  ${YELLOW}[WARN]${NC} 串口存在但STM32无应答 (检查STM32供电/固件)"
        PASS=$((PASS+1))  # 非致命
    fi
elif [ -e "$SERIAL" ]; then
    echo -e "  ${RED}[FAIL]${NC} 串口$SERIAL权限不足, 执行: sudo chmod 666 $SERIAL"
    FAIL=$((FAIL+1))
else
    echo -e "  ${RED}[FAIL]${NC} 串口$SERIAL不存在, 检查接线"
    echo "    排查: ls /dev/ttyS* /dev/ttyUSB*"
    FAIL=$((FAIL+1))
fi
TOTAL=$((TOTAL+1))

# ==== 3. 摄像头 ====
echo -e "${YELLOW}[3/6] 摄像头状态${NC}"
CAM=$(ls /dev/video* 2>/dev/null | head -1)
if [ -n "$CAM" ]; then
    echo -e "  ${GREEN}[PASS]${NC} 摄像头已连接: $CAM"
    PASS=$((PASS+1))
else
    echo -e "  ${YELLOW}[WARN]${NC} 未检测到摄像头 (Mock模式可继续)"
    PASS=$((PASS+1))
fi
TOTAL=$((TOTAL+1))

# ==== 4. 模型文件 ====
echo -e "${YELLOW}[4/6] AI模型文件${NC}"
MODEL=$(find /opt/defect-detection/model -name "*.rknn" 2>/dev/null | head -1)
if [ -n "$MODEL" ]; then
    MODEL_SIZE=$(du -h "$MODEL" 2>/dev/null | cut -f1)
    echo -e "  ${GREEN}[PASS]${NC} 模型文件: $(basename "$MODEL") ($MODEL_SIZE)"
    PASS=$((PASS+1))
elif [ -f "model/best_final_int8.rknn" ]; then
    echo -e "  ${GREEN}[PASS]${NC} 模型文件: model/best_final_int8.rknn (本地)"
    PASS=$((PASS+1))
else
    echo -e "  ${RED}[FAIL]${NC} 模型文件缺失! 检查 model/ 目录"
    FAIL=$((FAIL+1))
fi
TOTAL=$((TOTAL+1))

# ==== 5. systemd 服务 ====
echo -e "${YELLOW}[5/6] systemd 服务状态${NC}"
if systemctl is-active --quiet defect-detection 2>/dev/null; then
    echo -e "  ${GREEN}[PASS]${NC} defect-detection.service 运行中"
    PASS=$((PASS+1))
elif systemctl is-enabled --quiet defect-detection 2>/dev/null; then
    echo -e "  ${YELLOW}[WARN]${NC} 服务已安装但未运行, 尝试启动..."
    sudo systemctl start defect-detection 2>/dev/null; sleep 2
    if systemctl is-active --quiet defect-detection 2>/dev/null; then
        echo -e "  ${GREEN}[PASS]${NC} 服务已自动启动"
        PASS=$((PASS+1))
    else
        echo -e "  ${RED}[FAIL]${NC} 服务启动失败"
        FAIL=$((FAIL+1))
    fi
else
    echo -e "  ${RED}[FAIL]${NC} systemd服务未安装"
    FAIL=$((FAIL+1))
fi
TOTAL=$((TOTAL+1))

# ==== 6. 磁盘空间 ====
echo -e "${YELLOW}[6/6] 磁盘空间${NC}"
AVAIL_MB=$(df /opt 2>/dev/null | awk 'NR>1{print int($4/1024)}' || echo "0")
if [ "$AVAIL_MB" -gt 100 ]; then
    echo -e "  ${GREEN}[PASS]${NC} 磁盘可用: ${AVAIL_MB}MB"
    PASS=$((PASS+1))
else
    echo -e "  ${RED}[FAIL]${NC} 磁盘空间不足: ${AVAIL_MB}MB (需>100MB)"
    FAIL=$((FAIL+1))
fi
TOTAL=$((TOTAL+1))

# ==== 汇总 ====
SCORE=0; [ $TOTAL -gt 0 ] && SCORE=$(( PASS * 100 / TOTAL ))
echo ""
echo -e "${CYAN}══════════════════════════════════════${NC}"
echo -e "  结果: ${GREEN}${PASS} PASS${NC}  ${RED}${FAIL} FAIL${NC}  健康度: ${SCORE}%"
echo -e "${CYAN}══════════════════════════════════════${NC}"

if [ $FAIL -gt 0 ]; then
    echo ""
    echo -e "${RED}⚠ 存在 ${FAIL} 项失败!${NC}"
    echo "  快速排查:"
    echo "    1. NPU:    ls -la /dev/dri/renderD*"
    echo "    2. 串口:   ls -l /dev/ttyS*"
    echo "    3. 模型:   ls -l /opt/defect-detection/model/"
    echo "    4. 日志:   journalctl -u defect-detection -n 20"
    echo "    5. 权限:   sudo chmod 666 /dev/ttyS4 /dev/dri/renderD129"
    exit 1
fi

echo -e "${GREEN}✅ 全部通过 — 可以上场演示!${NC}"
exit 0
