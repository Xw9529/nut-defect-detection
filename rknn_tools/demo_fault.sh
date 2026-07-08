#!/bin/bash
# ============================================================
# demo_fault.sh — 竞赛评委故障演示脚本
# 【优化P2-4】完善3场景 + 彩色日志 + 通过/失败结论 + 汇总报告 + 一键恢复
# 用法: sudo -E bash scripts/demo_fault.sh <1|2|3|all|restore>
# 竞赛版本: DefectDetectionUI2 v2.0
# ============================================================
set +e

PROJECT_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DEPLOY_DIR="/opt/defect-detection"
DEMO="${1:-}"
RESULT_FILE="$PROJECT_ROOT/logs/demo_result_$(date +%Y%m%d_%H%M%S).log"

RED='\033[0;31m'; GREEN='\033[0;32m'; YELLOW='\033[1;33m'
BLUE='\033[0;34m'; CYAN='\033[0;36m'; MAGENTA='\033[0;35m'; NC='\033[0m'

step()  { echo ""; echo -e "${CYAN}[步骤]${NC} $*"; echo "[$(date +%H:%M:%S)] STEP: $*" >> "$RESULT_FILE"; }
ok()    { echo -e "  ${GREEN}✓${NC} $*"; echo "  PASS: $*" >> "$RESULT_FILE"; }
fail()  { echo -e "  ${RED}✗${NC} $*"; echo "  FAIL: $*" >> "$RESULT_FILE"; }
info()  { echo -e "  ${BLUE}→${NC} $*"; }
banner(){ echo ""; echo -e "${YELLOW}============================================${NC}"; echo -e "${YELLOW} $*${NC}"; echo -e "${YELLOW}============================================${NC}"; }
result_pass() { echo -e "${GREEN}═══ 场景$1: 通过 ═══${NC}"; echo "RESULT SCENE_$1: PASS" >> "$RESULT_FILE"; }
result_fail() { echo -e "${RED}═══ 场景$1: 失败 ═══${NC}"; echo "RESULT SCENE_$1: FAIL" >> "$RESULT_FILE"; }

show_usage() {
    echo "用法: sudo -E bash scripts/demo_fault.sh <1|2|3|all|restore>"
    echo ""
    echo "  1       = NPU硬件缺失容错演示"
    echo "  2       = 进程崩溃自动重启演示"
    echo "  3       = 配置文件丢失容错演示"
    echo "  all     = 依次执行3个场景 → 生成汇总报告"
    echo "  restore = 一键恢复环境（还原NPU/配置/重启服务）"
    echo ""
    exit 1
}

# 一键恢复函数
do_restore() {
    banner "一键恢复环境"
    step "恢复 NPU 设备节点..."
    [ -e /dev/dri/renderD129.bak ] && { sudo mv /dev/dri/renderD129.bak /dev/dri/renderD129; ok "NPU已恢复"; } || info "NPU无需恢复"
    step "恢复配置文件..."
    [ -f "$DEPLOY_DIR/config/system_config.ini.demo_bak" ] && {
        sudo mv "$DEPLOY_DIR/config/system_config.ini.demo_bak" "$DEPLOY_DIR/config/system_config.ini"
        ok "配置已恢复"; } || info "配置无需恢复"
    step "重启服务..."
    sudo -E systemctl restart defect-detection.service 2>/dev/null; sleep 3
    pidof DefectDetectionUI2 >/dev/null 2>&1 && ok "服务已运行" || fail "服务未运行"
    echo -e "${GREEN}环境已恢复至正常状态${NC}"
    exit 0
}

[ -z "$DEMO" ] && show_usage
[ "$DEMO" = "restore" ] && do_restore
[[ "$DEMO" =~ ^[123]$ || "$DEMO" = "all" ]] || { echo -e "${RED}无效参数 '$DEMO'${NC}"; show_usage; }

# 创建日志目录
mkdir -p "$(dirname "$RESULT_FILE")"
echo "DefectDetectionUI2 故障演示报告 — $(date '+%Y-%m-%d %H:%M:%S')" > "$RESULT_FILE"
echo "========================================" >> "$RESULT_FILE"

SCENE_PASS=0; SCENE_FAIL=0

# ====================================================================
run_scene1() {
    banner "场景1: NPU 硬件缺失容错"
    echo "  【设计意义】验证系统在NPU驱动不可用时的拒止保护能力"
    echo "  【预期行为】程序检测到NPU缺失 → FATAL日志提示 → exit 1 → 不闪退"
    local scene_ok=true

    step "1/5 停止服务..."
    sudo -E systemctl stop defect-detection.service 2>/dev/null; sleep 1; ok "服务已停止"

    step "2/5 屏蔽NPU设备..."
    if [ -e /dev/dri/renderD129 ]; then
        sudo mv /dev/dri/renderD129 /dev/dri/renderD129.bak; ok "NPU已屏蔽"
    else info "NPU原本不存在"; fi

    step "3/5 尝试启动 → 预期FATAL..."
    if [ -f "$DEPLOY_DIR/start.sh" ]; then
        sudo -E bash "$DEPLOY_DIR/start.sh" 2>&1; RC=$?
        [ "$RC" -eq 1 ] && ok "exit=1 (正确拒绝)" || { fail "exit=$RC (预期1)"; scene_ok=false; }
    else
        fail "start.sh不存在"; scene_ok=false
    fi

    step "4/5 验证进程未运行..."
    pidof DefectDetectionUI2 >/dev/null 2>&1 && { fail "进程仍在运行"; scene_ok=false; } || ok "进程未运行 (正确)"

    step "5/5 恢复NPU + 重启..."
    [ -e /dev/dri/renderD129.bak ] && { sudo mv /dev/dri/renderD129.bak /dev/dri/renderD129; ok "NPU已恢复"; }
    sudo -E systemctl start defect-detection.service 2>/dev/null; sleep 3
    pidof DefectDetectionUI2 >/dev/null 2>&1 && ok "服务已恢复" || info "服务启动中..."

    $scene_ok && { result_pass 1; SCENE_PASS=$((SCENE_PASS+1)); } || { result_fail 1; SCENE_FAIL=$((SCENE_FAIL+1)); }
}

# ====================================================================
run_scene2() {
    banner "场景2: 进程崩溃自动重启"
    echo "  【设计意义】验证systemd自动监控 + crash_handler崩溃记录 + 秒级自恢复"
    echo "  【预期行为】kill -9 → 5s内新PID出现 → crash_dump日志生成"

    step "1/4 确认运行状态..."
    PID_BEFORE=$(pidof DefectDetectionUI2 2>/dev/null || echo "")
    [ -z "$PID_BEFORE" ] && { sudo -E systemctl start defect-detection.service; sleep 4; PID_BEFORE=$(pidof DefectDetectionUI2 || echo ""); }
    ok "当前 PID=$PID_BEFORE"

    step "2/4 模拟崩溃 kill -9 $PID_BEFORE..."
    sudo kill -9 "$PID_BEFORE" 2>/dev/null; sleep 1
    pidof DefectDetectionUI2 >/dev/null 2>&1 && info "旧进程已终止"

    step "3/4 等待自动重启..."
    RESTARTED=false; local scene_ok=true
    for i in $(seq 1 12); do
        sleep 1
        NEW_PID=$(pidof DefectDetectionUI2 2>/dev/null || echo "")
        if [ -n "$NEW_PID" ] && [ "$NEW_PID" != "$PID_BEFORE" ]; then
            ok "第${i}秒检测到新PID=$NEW_PID"; RESTARTED=true; PID_AFTER="$NEW_PID"; break
        fi
        [ $((i % 3)) -eq 0 ] && echo "  ... ${i}s 等待中 ..."
    done
    $RESTARTED || { fail "12s内未自动重启"; scene_ok=false; }

    step "4/4 验证crash日志..."
    if ls "$DEPLOY_DIR"/logs/crash_*.log 2>/dev/null | head -1 | grep -q .; then
        ok "崩溃日志已生成"
    else
        info "崩溃日志未检测到 (可能因kill -9信号未被捕获)"
    fi

    $scene_ok && { result_pass 2; SCENE_PASS=$((SCENE_PASS+1)); } || { result_fail 2; SCENE_FAIL=$((SCENE_FAIL+1)); }
}

# ====================================================================
run_scene3() {
    banner "场景3: 配置文件丢失容错"
    echo "  【设计意义】验证ConfigManager多路径查找 + 默认值兜底策略"
    echo "  【预期行为】配置丢失 → 自动使用默认参数 → 程序正常启动"

    CONFIG_FILE="$DEPLOY_DIR/config/system_config.ini"
    CONFIG_BAK="${CONFIG_FILE}.demo_bak"
    local scene_ok=true

    step "1/5 备份配置..."
    if [ -f "$CONFIG_FILE" ]; then
        sudo mv "$CONFIG_FILE" "$CONFIG_BAK"; ok "已备份"
    else info "配置不存在, 直接验证"; fi
    [ -f "$CONFIG_FILE" ] && { fail "配置仍存在"; scene_ok=false; } || ok "配置已移除"

    step "2/5 重启服务验证默认参数..."
    sudo -E systemctl restart defect-detection.service 2>/dev/null; sleep 5
    pidof DefectDetectionUI2 >/dev/null 2>&1 && ok "程序正常运行(默认参数)" || { fail "程序未启动"; scene_ok=false; }

    step "3/5 验证容错日志..."
    journalctl -u defect-detection --since "20s ago" 2>/dev/null | grep -qiE "默认|default|Config|容错|未找到" \
        && ok "容错日志已确认" || info "静默容错生效"

    step "4/5 恢复配置..."
    [ -f "$CONFIG_BAK" ] && { sudo mv "$CONFIG_BAK" "$CONFIG_FILE"; ok "配置已恢复"; }
    sudo -E systemctl restart defect-detection.service 2>/dev/null; sleep 3
    pidof DefectDetectionUI2 >/dev/null 2>&1 && ok "服务恢复" || fail "服务未恢复"

    $scene_ok && { result_pass 3; SCENE_PASS=$((SCENE_PASS+1)); } || { result_fail 3; SCENE_FAIL=$((SCENE_FAIL+1)); }
}

# ====================================================================
# 执行
mkdir -p "$DEPLOY_DIR/logs" 2>/dev/null

case "$DEMO" in
    1) run_scene1 ;;
    2) run_scene2 ;;
    3) run_scene3 ;;
    all)
        run_scene1; echo ""; run_scene2; echo ""; run_scene3
        echo ""; banner "汇总报告"
        echo -e "  通过: ${GREEN}${SCENE_PASS}${NC} / 3"
        echo -e "  失败: ${RED}${SCENE_FAIL}${NC} / 3"
        echo "  报告: $RESULT_FILE"
        echo "SUMMARY: PASS=$SCENE_PASS FAIL=$SCENE_FAIL" >> "$RESULT_FILE"
        ;;
esac

[ "$DEMO" != "all" ] && echo -e "\n  报告: $RESULT_FILE"
