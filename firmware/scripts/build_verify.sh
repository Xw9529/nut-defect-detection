#!/bin/bash
echo "╔══════════════════════════════════════════════════════════╗"
echo "║  工业缺陷检测系统 — moc -p 双保险编译校验              ║"
echo "║  Target: RK3588 ARM64 (GCC 11.2 + Qt 5.15)             ║"
echo "╚══════════════════════════════════════════════════════════╝"
set -e

echo -e "\n=== [1/5] 清理构建缓存 ==="
rm -rf moc obj Makefile
echo "  [OK] moc/ obj/ Makefile 已删除"

echo -e "\n=== [2/5] qmake 生成 Makefile ==="
qmake CONFIG+=rk3588 DefectDetectionUI2.pro
echo "  [OK] Makefile 生成成功"

echo -e "\n=== [3/5] 校验: Makefile 中每条 moc 命令必须携带 -p ==="
MOC_COUNT=$(grep -c 'moc' Makefile 2>/dev/null || echo 0)
MOC_P_COUNT=$(grep -c 'moc.*-p' Makefile 2>/dev/null || echo 0)
echo "  Makefile 中 moc 调用总数: $MOC_COUNT"
echo "  含 -p 的调用数: $MOC_P_COUNT"

if [ "$MOC_P_COUNT" -lt 1 ]; then
    echo "  [FAIL] Makefile 中无任何 moc 命令携带 -p，请检查.pro配置"
    exit 1
fi

# 过滤注释、变量定义，只检查实际执行命令
MOC_LINES=$(grep 'moc' Makefile | grep -v '^#' | grep -v 'QMAKE_MOC' | grep -v 'MOC_BIN')
MOC_WITHOUT_P=$(echo "$MOC_LINES" | grep -v -- '-p' || true)
if [ -n "$MOC_WITHOUT_P" ]; then
    echo "  [WARN] 存在缺少 -p 的moc命令："
    echo "$MOC_WITHOUT_P"
    exit 1
else
    echo "  [PASS] 全部 moc 命令均携带 -p"
    echo "  --- 示例命令 ---"
    echo "$MOC_LINES" | head -1
fi

echo -e "\n=== [4/5] 全量编译 make -j$(nproc) ==="
make -j$(nproc)

echo -e "\n=== [5/5] 编译结果判定 ==="
echo "  [PASS] 编译成功，无std解析报错！"
echo ""
echo "╔══════════════════════════════════════════════════════════╗"
echo "║  编译校验通过 — 可执行文件生成完成                      ║"
echo "╚══════════════════════════════════════════════════════════╝"
