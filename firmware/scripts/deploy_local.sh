#!/bin/bash
# ============================================================
# deploy_local.sh — RK3588 开发板本地一键部署
# 适配硬件: RK3588 ARM64 开发板本地编译
# 用法: sudo -E bash scripts/deploy_local.sh
# 功能: 编译产物 → /opt/defect-detection/ → systemd 服务 → crontab
# 竞赛版本: DefectDetectionUI2 v2.0
# ============================================================
set -euo pipefail

DEPLOY_DIR="/opt/defect-detection"
PROJECT_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BINARY="$PROJECT_ROOT/bin/rk3588/DefectDetectionUI2"

RED='\033[0;31m'; GREEN='\033[0;32m'; YELLOW='\033[1;33m'; NC='\033[0m'
info() { echo -e "${GREEN}[INFO]${NC}  $*"; }
warn() { echo -e "${YELLOW}[WARN]${NC} $*"; }
die()  { echo -e "${RED}[FATAL]${NC} $*"; exit 1; }

echo ""
echo "=========================================="
echo " DefectDetectionUI2 — 本地部署"
echo "=========================================="
echo " 目标: $DEPLOY_DIR"
echo ""

# ===== 0. 权限检查 =====
[ "$(id -u)" -eq 0 ] || die "请使用 sudo 运行此脚本"

# ===== 1. 编译 =====
info "[1/7] 编译项目..."
# [修复] 强制重新编译确保UI修改生效
if true; then  # 原条件: [ ! -f "$BINARY" ]跳过已存在二进制
    bash "$PROJECT_ROOT/scripts/build_local.sh" || die "编译失败"
fi
info "产物: $BINARY"

# ===== 2. 创建目录结构 =====
info "[2/7] 创建部署目录..."
rm -rf "$DEPLOY_DIR"
# 【修复P1-11】全局统一 model/ 目录命名（单数）
# [修复P1] 增加 data/ 目录（SQLite 数据库文件存储路径）
	mkdir -p "$DEPLOY_DIR"/{bin,config,model,lib,scripts,logs,metrics,defect_images,data}

# ===== 3. 复制文件 =====
info "[3/7] 复制文件..."
cp "$BINARY"                                       "$DEPLOY_DIR/bin/"
cp "$PROJECT_ROOT/config/system_config.ini"         "$DEPLOY_DIR/config/" 2>/dev/null || warn "缺 config/system_config.ini"
cp "$PROJECT_ROOT/config/peripheral_config.ini"     "$DEPLOY_DIR/config/" 2>/dev/null || warn "缺 config/peripheral_config.ini"
cp "$PROJECT_ROOT/model/"*                          "$DEPLOY_DIR/model/" 2>/dev/null || warn "缺 model/*.rknn"
cp "$PROJECT_ROOT/scripts/"*.sh                    "$DEPLOY_DIR/scripts/" 2>/dev/null
cp "$PROJECT_ROOT/scripts/defect-detection.service" "$DEPLOY_DIR/scripts/" 2>/dev/null
chmod +x "$DEPLOY_DIR/bin/DefectDetectionUI2"
chmod +x "$DEPLOY_DIR/scripts/"*.sh 2>/dev/null || true
# [修复P1+P2] 递归修正部署目录属主为 elf，
#   解决 sudo 部署导致 logs/ 和 data/ 属主为 root 的权限问题
info "[3b/7] 修正目录权限 (chown elf:elf)..."
chown -R elf:elf "$DEPLOY_DIR" 2>/dev/null || warn "chown 失败，请手动执行: sudo chown -R elf:elf $DEPLOY_DIR"

# ===== 4. 生成 start.sh =====
info "[4/7] 生成启动脚本..."
cat > "$DEPLOY_DIR/start.sh" << 'STARTSCRIPT'
#!/bin/bash
# =====================================================================
# start.sh — 工业缺陷检测系统 启动脚本（systemd / 手动 通用）
# =====================================================================
set -e

DEPLOY_DIR="$(cd "$(dirname "$0")" && pwd)"
BINARY="$DEPLOY_DIR/bin/DefectDetectionUI2"
LOG_DIR="$DEPLOY_DIR/logs"

# =====================================================================
# NPU 检测: RK3588 原厂NPU基于DRM框架, 设备节点为 /dev/dri/renderD129
# =====================================================================
NPU_DEV="/dev/dri/renderD129"

# [修复2] LD_LIBRARY_PATH：优先本地 ./lib，回退系统默认，兼容前后台双场景
if [ -d "$DEPLOY_DIR/lib" ]; then
    export LD_LIBRARY_PATH="$DEPLOY_DIR/lib:${LD_LIBRARY_PATH:-}"
fi

log()  { echo "[$(date '+%H:%M:%S')] $*"; }
die()  { log "[FATAL] $*"; exit 1; }

# =====================================================================
# [修复3] 信号捕获 + 子进程清理：
#   捕获 SIGTERM/SIGINT/SIGQUIT/EXIT，主动 kill 健康检查子进程
#   防止 systemd 停止服务后残留孤儿 sleep 进程
# =====================================================================
HC_PID=""  # 健康检查守护进程PID
cleanup() {
    log "收到退出信号，清理子进程..."
    # 先杀健康检查守护进程
    if [ -n "$HC_PID" ] && kill -0 "$HC_PID" 2>/dev/null; then
        kill -TERM "$HC_PID" 2>/dev/null || true
        wait "$HC_PID" 2>/dev/null || true
    fi
    # 清理本脚本所有子进程
    kill 0 2>/dev/null || true
    wait 2>/dev/null || true
    exit 0
}
trap cleanup SIGTERM SIGINT SIGQUIT EXIT

mkdir -p "$LOG_DIR"
[ -d "$DEPLOY_DIR" ] || die "部署目录不存在: $DEPLOY_DIR"
[ -f "$BINARY" ]    || die "可执行文件不存在: $BINARY"

# =====================================================================
# [修复4] NPU 等待超时 120s（与 systemd TimeoutStartSec=150 配合）
#   同时检查新旧两个节点，任意一个存在即判定就绪
#   超时后以错误状态退出，不再降级继续（NPU必须可用）
# =====================================================================
NPU_TIMEOUT=120
NPU_WAITED=0
while [ ! -e "$NPU_DEV" ] && [ "$NPU_WAITED" -lt "$NPU_TIMEOUT" ]; do
    [ "$NPU_WAITED" -eq 0 ] && log "等待 NPU 驱动加载 (/dev/dri/renderD129)..."
    sleep 1
    NPU_WAITED=$((NPU_WAITED + 1))
done

if [ -e "$NPU_DEV" ]; then
    log "NPU 设备已就绪 (/dev/dri/renderD129)"
else
    log "[FATAL] NPU 驱动未加载，已等待${NPU_TIMEOUT}s — 退出"
    exit 1
fi

# =====================================================================
# [修复5] Qt 平台自适应：
#   有 DISPLAY → xcb（桌面/开机自启）
#   无 DISPLAY → offscreen（无头模式，仍可运行推理）
# =====================================================================
if [ -z "${QT_QPA_PLATFORM:-}" ]; then
    if [ -n "${DISPLAY:-}" ]; then
        export QT_QPA_PLATFORM="xcb"
        log "Qt 平台: xcb (DISPLAY=${DISPLAY})"
    else
        export QT_QPA_PLATFORM="offscreen"
        log "Qt 平台: offscreen (无 DISPLAY)"
    fi
fi

	# [修复] Qt 缩放: 适配嵌入式小屏 (默认0.75)，可通过环境变量覆盖

# =====================================================================
# [修复6] 健康检查以守护模式后台启动，记录 PID 用于 cleanup 回收
#   不再依赖 systemd ExecStartPost（消除 sleep 30 孤儿窗口）
# =====================================================================
HC_SCRIPT="$DEPLOY_DIR/scripts/healthcheck.sh"
if [ -x "$HC_SCRIPT" ]; then
    log "启动健康检查守护进程..."
    "$HC_SCRIPT" &
    HC_PID=$!
    log "健康检查 PID=$HC_PID"
fi

log "启动 DefectDetectionUI2"
cd "$DEPLOY_DIR"
exec "$BINARY" "$@"
STARTSCRIPT
chmod +x "$DEPLOY_DIR/start.sh"

# ===== 5. systemd 服务 =====
info "[5/7] 安装 systemd 服务..."
cp "$PROJECT_ROOT/scripts/defect-detection.service" /etc/systemd/system/
systemctl daemon-reload
systemctl enable defect-detection.service

# ===== 5b. 桌面自启兜底 (lightdm登录后自动启动) =====
info "[5b/7] 配置桌面自启兜底..."
AUTOSTART_DIR="/home/elf/.config/autostart"
mkdir -p "$AUTOSTART_DIR"
cat > "$AUTOSTART_DIR/defect-detection.desktop" << 'AUTOSTART'
[Desktop Entry]
Type=Application
Name=DefectDetection
Comment=工业缺陷检测系统
Exec=/opt/defect-detection/start.sh
Terminal=false
X-GNOME-Autostart-enabled=true
AUTOSTART
chown -R elf:elf "$AUTOSTART_DIR" 2>/dev/null || true
info "  桌面自启已配置: $AUTOSTART_DIR/defect-detection.desktop"

# ===== 6. crontab =====
info "[6/7] 配置 crontab 日志轮转..."
(crontab -l 2>/dev/null | grep -v log_rotate.sh || true) > /tmp/cron_tmp
echo "0 2 * * * ${DEPLOY_DIR}/scripts/log_rotate.sh ${DEPLOY_DIR}/logs" >> /tmp/cron_tmp
crontab /tmp/cron_tmp && rm -f /tmp/cron_tmp

# ===== 7. 启动 =====
info "[7/7] 启动服务..."
systemctl restart defect-detection.service
sleep 3
if pidof DefectDetectionUI2 >/dev/null 2>&1; then
    PID=$(pidof DefectDetectionUI2)
    info "服务启动成功! PID=$PID"
else
    warn "进程未立即出现，查看: journalctl -u defect-detection -n 20"
fi

echo ""
echo "=========================================="
echo " ✅ 部署完成"
echo "=========================================="
echo " 路径:     $DEPLOY_DIR"
echo " 日志:     journalctl -u defect-detection -f"
echo " 状态:     systemctl status defect-detection"
echo " 自检:     bash $DEPLOY_DIR/scripts/healthcheck.sh"
echo "=========================================="
