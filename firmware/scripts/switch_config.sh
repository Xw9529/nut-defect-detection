#!/bin/bash
# ============================================================
# switch_config.sh — 竞赛现场一键配置切换脚本
# 适配硬件: RK3588 ARM64 开发板
# 用法: sudo -E bash scripts/switch_config.sh <conservative|aggressive|default>
# 竞赛版本: DefectDetectionUI2 v2.0 冲奖优化
# ============================================================
set -euo pipefail

RED='\033[0;31m'; GREEN='\033[0;32m'; YELLOW='\033[1;33m'; CYAN='\033[0;36m'; NC='\033[0m'

PROJECT_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CONFIG_DIR="$PROJECT_ROOT/config"
DEPLOY_CONFIG_DIR="/opt/defect-detection/config"

usage() {
    echo ""
    echo -e "${CYAN}╔══════════════════════════════════════════════════════╗${NC}"
    echo -e "${CYAN}║   DefectDetectionUI2 v2.0 — 一键配置切换脚本       ║${NC}"
    echo -e "${CYAN}╚══════════════════════════════════════════════════════╝${NC}"
    echo ""
    echo "  用法: bash scripts/switch_config.sh <模式>"
    echo ""
    echo "  模式:"
    echo -e "    ${GREEN}conservative${NC}  — 保守模式: 高阈值低误检，适合评委严格验收"
    echo -e "    ${YELLOW}aggressive${NC}    — 激进模式: 低阈值低漏检，适合严苛考核场景"
    echo -e "    ${CYAN}default${NC}       — 默认模式: 平衡参数，适合常规演示"
    echo ""
    echo "  status         — 查看当前配置模式与关键参数摘要"
    echo "  切换后自动重启 defect-detection 服务并打印当前配置摘要"
    exit 1
}

MODE="${1:-}"
[ -z "$MODE" ] && usage

# 国赛冲刺：status命令 — 查看当前配置模式
if [ "$MODE" = "status" ]; then
    echo -e "${CYAN}════════════════════════════════════════════════════${NC}"
    echo -e "${CYAN}  当前配置状态${NC}"
    echo -e "${CYAN}════════════════════════════════════════════════════${NC}"
    CONF="$CONFIG_DIR/system_config.ini"
    [ -f "$CONF" ] || { echo -e "${RED}配置文件不存在${NC}"; exit 1; }
    echo "  ConfThreshold = $(grep '^ConfThreshold=' "$CONF" | head -1 | cut -d= -f2)"
    echo "  SkipFrame     = $(grep '^SkipFrame=' "$CONF" | head -1 | cut -d= -f2)"
    echo "  NmsThreshold  = $(grep '^NmsThreshold=' "$CONF" | head -1 | cut -d= -f2)"
    echo "  MinDefectArea = $(grep '^MinDefectArea=' "$CONF" | head -1 | cut -d= -f2)"
    if systemctl is-active --quiet defect-detection 2>/dev/null; then
        echo -e "  服务状态:     ${GREEN}运行中 ✓${NC}"
    else
        echo -e "  服务状态:     ${YELLOW}未运行${NC}"
    fi
    echo -e "${CYAN}════════════════════════════════════════════════════${NC}"
    exit 0
fi

[[ "$MODE" =~ ^(conservative|aggressive|default)$ ]] || {
    echo -e "${RED}[错误] 无效模式: '$MODE'${NC}"
    usage
}

# 映射到配置文件
case "$MODE" in
    conservative) SRC="system_config_conservative.ini" ;;
    aggressive)   SRC="system_config_aggressive.ini"   ;;
    default)      SRC="system_config.ini"              ;;
esac

echo ""
echo -e "${CYAN}==========================================${NC}"
echo -e "${CYAN}  竞赛配置切换: $MODE 模式${NC}"
echo -e "${CYAN}==========================================${NC}"
echo ""

# Step1: 验证源配置文件存在
SRC_FILE="$CONFIG_DIR/$SRC"
[ -f "$SRC_FILE" ] || {
    echo -e "${RED}[FATAL] 源配置文件不存在: $SRC_FILE${NC}"
    exit 1
}

# Step2: 备份当前配置
TIMESTAMP=$(date +%Y%m%d_%H%M%S)
BACKUP="$CONFIG_DIR/system_config_backup_${TIMESTAMP}.ini"
cp "$CONFIG_DIR/system_config.ini" "$BACKUP" 2>/dev/null || true
echo -e "${GREEN}[1/4]${NC} 当前配置已备份: $BACKUP"

# Step3: 复制目标配置为当前活动配置
cp "$SRC_FILE" "$CONFIG_DIR/system_config.ini"
echo -e "${GREEN}[2/4]${NC} 已切换为 $MODE 模式配置"

# Step4: 同步到部署目录（如果存在）
if [ -d "$DEPLOY_CONFIG_DIR" ]; then
    cp "$SRC_FILE" "$DEPLOY_CONFIG_DIR/system_config.ini" 2>/dev/null || {
        echo -e "${YELLOW}[WARN]${NC} 无法写入部署目录 $DEPLOY_CONFIG_DIR，可能需要 sudo"
    }
    echo -e "${GREEN}[3/4]${NC} 部署目录配置已同步"
else
    echo -e "${YELLOW}[3/4]${NC} 部署目录不存在，跳过同步（首次部署后自动创建）"
fi

# Step5: 重启服务
echo -e "${GREEN}[4/4]${NC} 重启 defect-detection 服务..."
if systemctl is-active --quiet defect-detection 2>/dev/null; then
    sudo systemctl restart defect-detection 2>/dev/null || {
        echo -e "${YELLOW}[WARN]${NC} systemctl restart 失败，尝试手动重启..."
        sudo systemctl stop  defect-detection 2>/dev/null || true
        sleep 1
        sudo systemctl start defect-detection 2>/dev/null || true
    }
    sleep 2
    if systemctl is-active --quiet defect-detection 2>/dev/null; then
        echo -e "${GREEN}  服务状态: 运行中 ✓${NC}"
    else
        echo -e "${RED}  服务状态: 未运行 ✗ 请检查 journalctl -u defect-detection${NC}"
    fi
else
    echo -e "${YELLOW}  服务未安装，跳过重启（首次部署后 systemd 自动管理）${NC}"
fi

# Step6: 打印当前配置摘要
echo ""
echo -e "${CYAN}════════════════════════════════════════════════════${NC}"
echo -e "${CYAN}  当前配置摘要 — $MODE 模式${NC}"
echo -e "${CYAN}════════════════════════════════════════════════════${NC}"

print_key() {
    local key="$1" label="$2"
    local val=$(grep "^${key}=" "$CONFIG_DIR/system_config.ini" 2>/dev/null | head -1 | cut -d= -f2)
    [ -z "$val" ] && val="(未设置)"
    printf "  %-22s : %s\n" "$label" "$val"
}

print_key "ConfThreshold"       "全局置信度阈值"
print_key "ConfThresholdScratch" "划痕阈值"
print_key "ConfThresholdChip"    "崩边阈值"
print_key "ConfThresholdStain"  "锈蚀阈值"
print_key "NmsThreshold"        "NMS阈值"
print_key "SkipFrame"           "跳帧数"
print_key "MinDefectArea"       "最小缺陷面积(px²)"
print_key "Bypass"              "过滤器旁路"

echo ""
echo -e "${GREEN}✅ 配置切换完成！${NC}"
echo -e "  恢复旧配置: cp $BACKUP $CONFIG_DIR/system_config.ini"
echo ""
