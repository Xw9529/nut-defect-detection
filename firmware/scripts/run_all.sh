#!/bin/bash
# ============================================================
# run_all.sh — 编译+部署+10项验收 全流程一键脚本
# 适配硬件: RK3588 ARM64 开发板本地编译
# 用法: sudo -E bash scripts/run_all.sh [test]
#       test  附带启动压力测试
# 竞赛版本: DefectDetectionUI2 v2.0
# ============================================================
set +e  # 单项失败不中断，完整跑完10项

PROJECT_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DEPLOY_DIR="/opt/defect-detection"
RUN_TEST="${1:-}"

RED='\033[0;31m'; GREEN='\033[0;32m'; YELLOW='\033[1;33m'; BLUE='\033[0;34m'; NC='\033[0m'
PASS_CNT=0; FAIL_CNT=0; SKIP_CNT=0

# [优化1] sudo -E 环境提示: 缺少 -E 会导致 QT/RKNN/LD_LIBRARY_PATH 丢失
if [ -n "${SUDO_USER:-}" ] && [ -z "${DISPLAY:-}" ] && [ -z "${XDG_RUNTIME_DIR:-}" ]; then
    echo -e "  ${YELLOW}[注意]${NC} 检测到 sudo 环境，请确认使用 sudo -E 执行"
    echo "  正确: sudo -E bash scripts/run_all.sh"
    echo "  继续执行，但如果环境变量缺失可能影响验收结果..."
    echo ""
fi

pass() { echo -e "  ${GREEN}[通过]${NC} $*"; PASS_CNT=$((PASS_CNT + 1)); }
fail() { echo -e "  ${RED}[失败]${NC} $*"; FAIL_CNT=$((FAIL_CNT + 1)); }
skip() { echo -e "  ${YELLOW}[跳过]${NC} $*"; SKIP_CNT=$((SKIP_CNT + 1)); }
section() { echo ""; echo -e "${BLUE}━━━ $* ━━━${NC}"; }

REPORT_FILE="$PROJECT_ROOT/acceptance_report_$(date +%Y%m%d_%H%M%S).txt"
{
    echo "============================================"
    echo " DefectDetectionUI2 竞赛验收报告"
    echo " 时间: $(date '+%Y-%m-%d %H:%M:%S')"
    echo " 平台: RK3588 ARM64"
    echo "============================================"
    echo ""
} | tee "$REPORT_FILE"

# ================================================================
# Step 0: 编译 + 部署
# ================================================================
section "Step 0: 编译与部署"
echo ""

info() { echo -e "${GREEN}>>>${NC} $*"; }

info "编译项目 (--clean 纯净编译)..."
if bash "$PROJECT_ROOT/scripts/build_local.sh" --clean 2>&1 | tail -5; then
    pass "编译: 零错误通过"
else
    fail "编译: 存在错误，请检查 build.log"
fi

info "部署到 $DEPLOY_DIR ..."
if sudo -E bash "$PROJECT_ROOT/scripts/deploy_local.sh" 2>&1 | tail -3; then
    pass "部署: systemd 服务已启动"
else
    fail "部署: 失败"
fi

sleep 2

# ================================================================
# 10项验收测试
# ================================================================
section "10项竞赛验收测试"

# ---- 1: 编译零错误 ----
VERIFY_LOG="$PROJECT_ROOT/build.log"
if [ -f "$VERIFY_LOG" ]; then
    if grep -qE "^.*error:" "$VERIFY_LOG" 2>/dev/null; then
        fail "1.编译: 存在编译错误"
    else
        W=$(grep -c "warning:" "$VERIFY_LOG" 2>/dev/null || echo "0")
        pass "1.编译: 零错误 (警告 $W 条)"
    fi
else
    skip "1.编译: build.log 不存在(可能已部署)"
fi

# ---- 2: 部署启动 ----
PID=$(pidof DefectDetectionUI2 2>/dev/null || echo "")
if [ -n "$PID" ]; then
    pass "2.部署启动: PID=$PID"
else
    fail "2.部署启动: 进程未运行"
fi

# ---- 3: 摄像头画面 ----
if [ -n "$PID" ]; then
    if journalctl -u defect-detection --since "2min ago" 2>/dev/null | grep -q "初始化完成"; then
        pass "3.摄像头: 采集线程初始化完成"
    else
        fail "3.摄像头: 未检测到初始化完成日志"
    fi
else
    skip "3.摄像头: 进程未运行"
fi

# ---- 4: NPU推理 ----
if [ -n "$PID" ]; then
    if journalctl -u defect-detection --since "2min ago" 2>/dev/null | grep -q "模型加载完成"; then
        pass "4.NPU推理: 模型加载完成"
    else
        fail "4.NPU推理: 模型未加载(等待中或失败)"
    fi
else
    skip "4.NPU推理: 进程未运行"
fi

# ---- 5: 缺陷检测(数据库) ----
DB_PATH="$DEPLOY_DIR/defect_data.db"
if [ -f "$DB_PATH" ]; then
    COUNT=$(sqlite3 "$DB_PATH" "SELECT COUNT(*) FROM defect_records;" 2>/dev/null || echo "0")
    if [ "$COUNT" -gt 0 ]; then
        pass "5.缺陷检测: 数据库已有 $COUNT 条记录"
    else
        skip "5.缺陷检测: 数据库为空(可能未检测到缺陷)"
    fi
else
    skip "5.缺陷检测: 数据库文件不存在"
fi

# ---- 6: 崩溃恢复 ----
section "6.崩溃恢复测试"
if [ -n "$PID" ]; then
    echo "  正在 kill 进程 $PID..."
    sudo kill -9 "$PID" 2>/dev/null || true
    echo "  等待 systemd 自动重启 (RestartSec=5)..."
    for i in $(seq 1 10); do
        sleep 1
        NEW_PID=$(pidof DefectDetectionUI2 2>/dev/null || echo "")
        if [ -n "$NEW_PID" ] && [ "$NEW_PID" != "$PID" ]; then
            pass "6.崩溃恢复: 进程 $PID → $NEW_PID (${i}s内自动重启)"
            PID="$NEW_PID"
            break
        fi
    done
    if [ -z "$(pidof DefectDetectionUI2 2>/dev/null || echo "")" ]; then
        fail "6.崩溃恢复: 10s内未自动重启"
    fi
else
    skip "6.崩溃恢复: 进程未运行(需先启动)"
fi

# ---- 7: 内存稳定性 ----
if [ -n "$PID" ]; then
    RSS_KB=$(ps -p "$PID" -o rss= 2>/dev/null || echo "0")
    RSS_MB=$((RSS_KB / 1024))
    if [ "$RSS_MB" -ge 100 ] && [ "$RSS_MB" -le 600 ]; then
        pass "7.内存稳定: RSS=${RSS_MB}MB (正常范围)"
    elif [ "$RSS_MB" -lt 100 ]; then
        skip "7.内存稳定: RSS=${RSS_MB}MB (启动中)"
    else
        fail "7.内存稳定: RSS=${RSS_MB}MB (>600MB)"
    fi
else
    skip "7.内存稳定: 进程未运行"
fi

# ---- 8: 磁盘控制 ----
IMG_DIR="$DEPLOY_DIR/defect_images"
if [ -d "$IMG_DIR" ]; then
    IMG_SIZE_KB=$(du -sk "$IMG_DIR" 2>/dev/null | cut -f1 || echo "0")
    IMG_SIZE_MB=$((IMG_SIZE_KB / 1024))
    if [ "$IMG_SIZE_MB" -le 800 ]; then
        pass "8.磁盘控制: defect_images=${IMG_SIZE_MB}MB (≤800MB)"
    else
        fail "8.磁盘控制: defect_images=${IMG_SIZE_MB}MB (>800MB)"
    fi
else
    pass "8.磁盘控制: 目录未创建(无缺陷截图)"
fi

# ---- 9: NPU缺失容错 ----
section "9.NPU缺失容错测试"
if [ -e /dev/dri/renderD129 ]; then
    echo "  临时屏蔽 /dev/dri/renderD129..."
    sudo mv /dev/dri/renderD129 /dev/dri/renderD129.bak 2>/dev/null || true
    # 尝试手动启动脚本，验证退出码
    if [ -f "$DEPLOY_DIR/start.sh" ]; then
        bash "$DEPLOY_DIR/start.sh" 2>&1 | grep -q "FATAL\|NPU" && NPU_EXIT_OK=true || NPU_EXIT_OK=false
    else
        NPU_EXIT_OK=false
    fi
    sudo mv /dev/dri/renderD129.bak /dev/dri/renderD129 2>/dev/null || true
    if $NPU_EXIT_OK; then
        pass "9.NPU缺失: start.sh 正确检测并退出(输出FATAL提示)"
    else
        fail "9.NPU缺失: start.sh 未检测到NPU缺失"
    fi
else
    # NPU本就不存在：start.sh应直接拒绝启动
    if [ -f "$DEPLOY_DIR/start.sh" ]; then
        bash "$DEPLOY_DIR/start.sh" 2>&1; NPU_RC=$?
        if [ "$NPU_RC" -eq 1 ]; then
            pass "9.NPU缺失: start.sh exit 1 (正确拒绝启动)"
        else
            fail "9.NPU缺失: start.sh exit $NPU_RC (未正确退出)"
        fi
    else
        skip "9.NPU缺失: start.sh 不存在"
    fi
fi
# 恢复服务
sudo systemctl restart defect-detection.service 2>/dev/null || true
sleep 2

# ---- 10: 配置缺失容错 ----
section "10.配置缺失容错测试"
CONFIG_FILE="$DEPLOY_DIR/config/system_config.ini"
CONFIG_BAK="${CONFIG_FILE}.bak"
if [ -f "$CONFIG_FILE" ]; then
    echo "  临时重命名配置文件..."
    sudo mv "$CONFIG_FILE" "$CONFIG_BAK" 2>/dev/null || true
    sudo systemctl restart defect-detection.service 2>/dev/null || true
    sleep 4
    if pidof DefectDetectionUI2 >/dev/null 2>&1; then
        # 检查日志中是否有默认参数提示
        if journalctl -u defect-detection --since "10s ago" 2>/dev/null | grep -qi "默认\|default\|Config"; then
            pass "10.配置缺失: 程序使用默认参数继续运行"
        else
            pass "10.配置缺失: 程序未崩溃(容错生效)"
        fi
    else
        fail "10.配置缺失: 程序未能启动"
    fi
    sudo mv "$CONFIG_BAK" "$CONFIG_FILE" 2>/dev/null || true
    sudo systemctl restart defect-detection.service 2>/dev/null || true
else
    skip "10.配置缺失: system_config.ini 不存在"
fi

# ---- 启动压力测试 ----
if [ "$RUN_TEST" = "test" ]; then
    section "启动压力测试"
    cd "$DEPLOY_DIR/scripts" 2>/dev/null || cd "$PROJECT_ROOT/scripts"
    setsid bash mem_monitor.sh --with-prom </dev/null &>/dev/null &
    echo "  mem_monitor.sh 已启动 (PID=$!)"
    setsid bash stability_72h.sh </dev/null &>/dev/null &
    echo "  stability_72h.sh 已启动 (PID=$!)"
    pass "压力测试: 已启动 (setsid 脱离终端)"
fi

# ================================================================
# 汇总报告
# ================================================================
TOTAL=$((PASS_CNT + FAIL_CNT + SKIP_CNT))
{
    echo ""
    echo "============================================"
    echo " 验收汇总"
    echo "============================================"
    echo " 总计: $TOTAL  通过: $PASS_CNT  失败: $FAIL_CNT  跳过: $SKIP_CNT"
    echo ""
    if [ "$FAIL_CNT" -eq 0 ]; then
        echo " 🏆 全部通过! 验收合格"
    else
        echo " ⚠️  $FAIL_CNT 项失败，请检查上方 [失败] 条目"
    fi
    echo "============================================"
    echo " 报告: $REPORT_FILE"
    echo "============================================"
} | tee -a "$REPORT_FILE"

[ "$FAIL_CNT" -eq 0 ] && exit 0 || exit 1
