#!/bin/bash
# ============================================================
# deploy.sh — [DEPRECATED] 旧 PC→板端 SSH 远程部署脚本
# 适配硬件: PC 宿主机 (已废弃)
# 替代: 请在 RK3588 开发板上使用 deploy_local.sh
# 竞赛版本: DefectDetectionUI2 v2.0
# ============================================================
set -euo pipefail
#
# 流程: chroot编译 → 打包 → 上传 → 环境初始化 → systemd服务 → crontab → 启动
# ============================================================

BOARD_IP="${1:-192.168.1.100}"
BOARD_USER="${2:-root}"
# [FIX] 统一部署路径为 /opt/defect-detection（与 systemd WorkingDirectory 一致）
DEPLOY_DIR="/opt/defect-detection"
PROJECT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
# [FIX] 直接使用 build_rk3588_chroot.sh 产出的 deploy/ 目录
CHROOT_DEPLOY_DIR="$PROJECT_DIR/deploy"

RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
NC='\033[0m'

info()  { echo -e "${GREEN}[INFO]${NC}  $*"; }
warn()  { echo -e "${YELLOW}[WARN]${NC}  $*"; }
die()   { echo -e "${RED}[FATAL]${NC} $*"; exit 1; }

echo ""
echo "=========================================="
echo " DefectDetectionSystem — 一键部署"
echo "=========================================="
echo " 目标板:    ${BOARD_USER}@${BOARD_IP}"
echo " 部署路径:  ${DEPLOY_DIR}"
echo "=========================================="
echo ""

# ---- Step 1: 编译 ----
info "[1/8] 编译项目 (chroot aarch64)..."
cd "$PROJECT_DIR"
bash scripts/build_rk3588_chroot.sh
BINARY="$PROJECT_DIR/bin/rk3588/DefectDetectionUI2"
if [ ! -f "$BINARY" ]; then
    die "编译失败: 未找到 $BINARY"
fi
info "编译完成: $BINARY"

# ---- Step 2: 校验 deploy 目录完整性 ----
info "[2/8] 校验部署包完整性..."
REQUIRED_FILES=(
    "$CHROOT_DEPLOY_DIR/bin/DefectDetectionUI2"
    "$CHROOT_DEPLOY_DIR/config/system_config.ini"
    "$CHROOT_DEPLOY_DIR/start.sh"
)
MISSING=0
for f in "${REQUIRED_FILES[@]}"; do
    if [ ! -f "$f" ]; then
        warn "缺失: $f"
        MISSING=$((MISSING + 1))
    fi
done
if [ $MISSING -gt 0 ]; then
    die "部署包不完整，请检查 build_rk3588_chroot.sh 输出"
fi

# 【修复P1-11】补充 model/ 目录校验
if [ -z "$(ls -A "$CHROOT_DEPLOY_DIR/model/" 2>/dev/null)" ]; then
    warn "model/ 目录为空，程序启动后将无法加载 AI 模型"
    warn "请将 .rknn 模型文件放入 model/ 后重新编译"
fi
info "部署包校验通过"

# ---- Step 3: 上传到目标板 ----
info "[3/8] 上传到目标板 ${BOARD_USER}@${BOARD_IP}..."
ssh "${BOARD_USER}@${BOARD_IP}" "mkdir -p ${DEPLOY_DIR}" || die "无法创建远程目录 ${DEPLOY_DIR}"
scp -r "$CHROOT_DEPLOY_DIR"/* "${BOARD_USER}@${BOARD_IP}:${DEPLOY_DIR}/" || die "上传失败"
info "上传完成"

# ---- Step 4: 环境初始化 ----
info "[4/8] 板端环境初始化..."
ssh "${BOARD_USER}@${BOARD_IP}" "bash -c '
    cd ${DEPLOY_DIR}/scripts 2>/dev/null || cd ${DEPLOY_DIR}
    chmod +x *.sh 2>/dev/null || true
    # env_setup 修复 RKNN/RGA 动态库软链接 + 创建设备权限
    if [ -f env_setup.sh ]; then bash env_setup.sh; fi
'" || warn "环境初始化部分失败，请手动检查"
info "环境初始化完成"

# ---- Step 5: systemd 服务安装 ----
info "[5/8] 安装 systemd 服务..."
ssh "${BOARD_USER}@${BOARD_IP}" "bash -c '
    cp ${DEPLOY_DIR}/scripts/defect-detection.service /etc/systemd/system/
    systemctl daemon-reload
    systemctl enable defect-detection.service
'" || die "systemd 服务安装失败"
info "systemd 服务已安装并设为开机自启"

# ---- Step 6: crontab 日志轮转 ----
info "[6/8] 配置 crontab 日志轮转 (每日 2:00)..."
ssh "${BOARD_USER}@${BOARD_IP}" "bash -c '
    # 先移除旧条目，避免重复
    (crontab -l 2>/dev/null | grep -v log_rotate.sh || true) | crontab -
    # 追加新条目
    (crontab -l 2>/dev/null; echo \"0 2 * * * ${DEPLOY_DIR}/scripts/log_rotate.sh ${DEPLOY_DIR}/logs\") | crontab -
'" || warn "crontab 配置失败，日志轮转需手动设置"
info "crontab 日志轮转已配置"

# ---- Step 7: 环境检查 ----
info "[7/8] 板端环境检查..."
ssh "${BOARD_USER}@${BOARD_IP}" "cd ${DEPLOY_DIR}/scripts && bash env_check.sh" || {
    warn "环境检查有项目未通过，请查看上方输出"
    warn "如为可选依赖（如 libgpiod / V4L2 摄像头），程序可降级运行"
}
info "环境检查完成"

# ---- Step 8: 启动服务 ----
info "[8/8] 启动 defect-detection 服务..."
ssh "${BOARD_USER}@${BOARD_IP}" "systemctl start defect-detection.service" || {
    die "服务启动失败，请登录板端排查: ssh ${BOARD_USER}@${BOARD_IP} journalctl -u defect-detection -n 50"
}

# 等待 3 秒后验证进程
sleep 3
if ssh "${BOARD_USER}@${BOARD_IP}" "pidof DefectDetectionUI2" >/dev/null 2>&1; then
    PID=$(ssh "${BOARD_USER}@${BOARD_IP}" "pidof DefectDetectionUI2")
    info "服务启动成功! PID=$PID"
else
    warn "进程未立即出现，可能仍在加载模型..."
    warn "请稍后手动确认: ssh ${BOARD_USER}@${BOARD_IP} pidof DefectDetectionUI2"
fi

# ---- 完成 ----
echo ""
echo "=========================================="
echo " ✅ 部署完成！"
echo "=========================================="
echo ""
echo " 查看实时日志:"
echo "   ssh ${BOARD_USER}@${BOARD_IP} journalctl -u defect-detection -f"
echo ""
echo " 服务控制:"
echo "   ssh ${BOARD_USER}@${BOARD_IP} systemctl status defect-detection"
echo "   ssh ${BOARD_USER}@${BOARD_IP} systemctl stop defect-detection"
echo "   ssh ${BOARD_USER}@${BOARD_IP} systemctl restart defect-detection"
echo ""
echo " 压力测试（在板端启动）:"
echo "   ssh ${BOARD_USER}@${BOARD_IP} 'cd ${DEPLOY_DIR}/scripts && nohup bash mem_monitor.sh &'"
echo "   ssh ${BOARD_USER}@${BOARD_IP} 'cd ${DEPLOY_DIR}/scripts && nohup bash stability_72h.sh &'"
echo "   ssh ${BOARD_USER}@${BOARD_IP} 'cd ${DEPLOY_DIR}/scripts && bash disk_growth_check.sh'"
echo "=========================================="
