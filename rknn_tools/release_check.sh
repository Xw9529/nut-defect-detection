#!/bin/bash
# ============================================================
# release_check.sh — 交付包完整性校验工具
# 用法: bash scripts/release_check.sh
# 功能:
#   1. 校验release关键文件与主目录MD5一致性
#   2. 检查release中的临时文件(.o/.moc/.user)
#   3. 检查目录结构完整性
# ============================================================
set -euo pipefail

RED='\033[0;31m'; GREEN='\033[0;32m'; YELLOW='\033[1;33m'; CYAN='\033[0;36m'; NC='\033[0m'
PASS=0; FAIL=0; WARN=0

pass()  { echo -e "  ${GREEN}[PASS]${NC} $1"; PASS=$((PASS+1)); }
fail()  { echo -e "  ${RED}[FAIL]${NC} $1"; FAIL=$((FAIL+1)); }
warn()  { echo -e "  ${YELLOW}[WARN]${NC} $1"; WARN=$((WARN+1)); }

PROJECT_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
RELEASE="$PROJECT_ROOT/release/DefectDetectionSystem_参赛版"
SRC="$RELEASE/01_工程源码"
FW="$RELEASE/02_硬件固件"
DOC="$RELEASE/05_参赛文档"
SCRIPT="$RELEASE/04_部署脚本"
MODEL="$RELEASE/03_模型文件"

echo -e "${CYAN}╔══════════════════════════════════════════════╗${NC}"
echo -e "${CYAN}║   DefectDetectionUI2 交付包完整性校验       ║${NC}"
echo -e "${CYAN}╚══════════════════════════════════════════════╝${NC}"
echo ""

# === 1. 目录结构完整性 ===
echo -e "${CYAN}[1/4] 目录结构检查${NC}"
[ -d "$SRC" ]     && pass "01_工程源码/"     || fail "01_工程源码/ 缺失"
[ -d "$SRC/engine" ] && pass "  engine/"     || fail "  engine/ 缺失"
[ -d "$SRC/threads" ] && pass "  threads/"   || fail "  threads/ 缺失"
[ -d "$SRC/ui" ]   && pass "  ui/"           || fail "  ui/ 缺失"
[ -d "$SRC/utils" ] && pass "  utils/"       || fail "  utils/ 缺失"
[ -d "$SRC/common" ] && pass "  common/"     || fail "  common/ 缺失"
[ -d "$SRC/config" ] && pass "  config/"     || fail "  config/ 缺失"
[ -d "$FW" ]     && pass "02_硬件固件/"      || fail "02_硬件固件/ 缺失"
[ -d "$MODEL" ]  && pass "03_模型文件/"      || warn "03_模型文件/ 缺失(检查模型是否打包)"
[ -d "$SCRIPT" ] && pass "04_部署脚本/"      || fail "04_部署脚本/ 缺失"
[ -d "$DOC" ]    && pass "05_参赛文档/"      || fail "05_参赛文档/ 缺失"
[ -f "$RELEASE/项目使用说明.txt" ] && pass "项目使用说明.txt" || fail "项目使用说明.txt 缺失"

# === 2. 关键文件MD5校验 ===
echo ""
echo -e "${CYAN}[2/4] 关键文件MD5一致性校验${NC}"

check_md5() {
    local label="$1" src_path="$2" rel_path="$3"
    # 去掉release子目录前缀(01_工程源码/ / 02_硬件固件/ 等)映射到开发目录
    local dev_rel="${rel_path#*/}"   # 去掉第一个目录(如 01_工程源码/)
    local dev_file="$PROJECT_ROOT/$dev_rel"
    local rel_file="$RELEASE/$rel_path"
    if [ ! -f "$dev_file" ]; then
        warn "$label: 开发目录文件不存在 ($dev_file)"
        return
    fi
    if [ ! -f "$rel_file" ]; then
        fail "$label: release文件缺失 ($rel_file)"
        return
    fi
    local md5_dev=$(md5sum "$dev_file" 2>/dev/null | awk '{print $1}' || echo "")
    local md5_rel=$(md5sum "$rel_file" 2>/dev/null | awk '{print $1}' || echo "")
    if [ "$md5_dev" = "$md5_rel" ]; then
        pass "$label"
    else
        fail "$label: MD5不一致! 开发=$md5_dev release=$md5_rel"
    fi
}

# 关键文件列表(P0/P1修复所在文件)
CRITICAL_FILES=(
    "yolov8.cpp:P0-3/P0-4/P1-1:01_工程源码/engine/yolov8.cpp"
    "mock_engine.cpp:P1-3:01_工程源码/engine/mock_engine.cpp"
    "detectionthread.cpp:P0-7:01_工程源码/threads/detectionthread.cpp"
    "postprocess_thread.cpp:P1-16/自适应:01_工程源码/threads/postprocess_thread.cpp"
    "camerathread.cpp:P0-6:01_工程源码/threads/camerathread.cpp"
    "workpiece_state.cpp:P0-5:01_工程源码/threads/workpiece_state.cpp"
    "serial_peripheral_ctrl.cpp:N-P1-1:01_工程源码/utils/serial_peripheral_ctrl.cpp"
    "thermal_monitor.h:N-P0-1:01_工程源码/utils/thermal_monitor.h"
    "debug_utils.h:P1-12:01_工程源码/common/debug_utils.h"
    "uart_parse.c:P0-1:02_硬件固件/mcu_firmware/stm32f103c8t6/Src/uart_parse.c"
    "light.c:P0-2:02_硬件固件/mcu_firmware/stm32f103c8t6/Src/light.c"
    "stm32f1xx_it.c:故障诊断:02_硬件固件/mcu_firmware/stm32f103c8t6/Src/stm32f1xx_it.c"
    "system_config.ini:配置:01_工程源码/config/system_config.ini"
)

for entry in "${CRITICAL_FILES[@]}"; do
    IFS=':' read -r fname desc path <<< "$entry"
    check_md5 "$fname ($desc)" "$PROJECT_ROOT/$path" "$path"
done

# === 3. 临时文件检查 ===
echo ""
echo -e "${CYAN}[3/4] 临时/调试文件检查${NC}"
# 排除STM32固件的合法Makefile
TEMP_COUNT=$(find "$RELEASE" -type f \( -name "*.o" -o -name "*.moc" -o -name "*.user" -o -name ".qmake.stash" -o -name "*.pro.user" -o \( -name "Makefile" -not -path "*/mcu_firmware/*" \) \) 2>/dev/null | wc -l)
if [ "$TEMP_COUNT" -eq 0 ]; then
    pass "未发现编译临时文件 (.o/.moc/.user等)"
else
    fail "发现 $TEMP_COUNT 个编译临时文件"
    find "$RELEASE" -type f \( -name "*.o" -o -name "*.moc" -o -name "*.user" \) 2>/dev/null | head -10 | while read f; do
        echo "    $f"
    done
fi

# 检查build目录
if [ -d "$SRC/build_rk3588" ] || [ -d "$SRC/build" ]; then
    fail "存在build编译目录，应清理"
else
    pass "无build编译目录残留"
fi

# === 4. 关键文档检查 ===
echo ""
echo -e "${CYAN}[4/4] 文档完整性检查${NC}"
[ -f "$DOC/系统设计文档.md" ] && pass "系统设计文档.md" || warn "系统设计文档.md"
[ -f "$DOC/答辩核心要点与问答预案.md" ] && pass "答辩预案.md" || warn "答辩预案.md"
[ -f "$DOC/硬件接线手册.md" ] && pass "硬件接线手册.md" || warn "硬件接线手册.md"
[ -f "$DOC/性能测试报告.md" ] && pass "性能测试报告.md" || warn "性能测试报告.md"
[ -f "$DOC/赛前部署全流程手册.md" ] && pass "赛前部署手册.md" || warn "赛前部署手册.md"

# === 汇总 ===
echo ""
echo -e "${CYAN}══════════════════════════════════════════════${NC}"
echo -e "  校验结果: ${GREEN}通过 $PASS${NC}  ${RED}失败 $FAIL${NC}  ${YELLOW}警告 $WARN${NC}"
echo -e "${CYAN}══════════════════════════════════════════════${NC}"

if [ "$FAIL" -gt 0 ]; then
    echo -e "${RED}交付包存在问题，请修复后重新校验！${NC}"
    exit 1
elif [ "$WARN" -gt 0 ]; then
    echo -e "${YELLOW}交付包基本完整，存在警告项，建议检查。${NC}"
    exit 0
else
    echo -e "${GREEN}✅ 交付包完整性校验通过，可以提交！${NC}"
    exit 0
fi
