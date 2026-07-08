#!/bin/bash
# ============================================================
# log_rotate.sh — 日志/截图/crash_dump 7天自动清理
# 适配硬件: RK3588 ARM64 开发板本地编译
# 用法: 由 crontab 每天2:00自动触发:
#       0 2 * * * /opt/defect-detection/scripts/log_rotate.sh
# 【修复P1-10】修正默认路径 /opt/DefectDetection → /opt/defect-detection
# 竞赛版本: DefectDetectionUI2 v2.0
# ============================================================
LOG_DIR="${1:-/opt/defect-detection/logs}"
RETENTION_DAYS=7

echo "[LogRotate] 清理 ${RETENTION_DAYS} 天前的日志..."
echo "[LogRotate] 目标目录: ${LOG_DIR}"

if [ ! -d "$LOG_DIR" ]; then
    echo "[LogRotate] 目录不存在，跳过"
    exit 0
fi

DELETED=$(find "$LOG_DIR" -name "*.log" -type f -mtime +${RETENTION_DAYS} -print -delete | wc -l)
echo "[LogRotate] 已删除 ${DELETED} 个旧日志文件"

# 清理 crash dump 文件
CRASH_DEL=$(find "$LOG_DIR" -name "crash_dump_*" -type f -mtime +${RETENTION_DAYS} -print -delete 2>/dev/null | wc -l)
echo "[LogRotate] 已删除 ${CRASH_DEL} 个旧崩溃转储"

# 清理 defect_images 旧截图
IMG_DIR="/opt/defect-detection/defect_images"
if [ -d "$IMG_DIR" ]; then
    IMG_DEL=$(find "$IMG_DIR" -name "*.jpg" -type f -mtime +${RETENTION_DAYS} -print -delete | wc -l)
    echo "[LogRotate] 已删除 ${IMG_DEL} 个旧缺陷截图"
fi

echo "[LogRotate] 完成"
