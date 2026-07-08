#!/bin/bash
# ============================================================
# fix_makefile.sh — [DEPRECATED] 旧 Makefile 后处理补丁
# 适配硬件: 旧 chroot 交叉编译环境 (已废弃)
# 替代: 新版 DefectDetectionUI2.pro 已从根本上解决 moc/x86_64 路径问题
# 竞赛版本: DefectDetectionUI2 v2.0
# ============================================================
# 当前 DefectDetectionUI2.pro 已经过完整重构:
#   - moc 标志已通过 QMAKE_MOC_OPTIONS += -DQ_MOC_RUN 正确设置
#   - 头文件已通过 #ifndef Q_MOC_RUN 隔离非 Qt 类型
#   - INCLUDEPATH 已清理, 不会混入错误架构路径
# 正常情况下不再需要执行本脚本。
#
# 如果遇到编译问题, 请先清理缓存后重试:
#   make clean && make
# 或在全新构建目录执行:
#   rm -rf bin/ obj/ moc/ rcc/ ui_gen/ && qmake && make
#
# 仅当 qmake 生成的 Makefile 仍混入 x86_64 路径时作为最后手段使用。
# =============================================================================
set -e

MAKEFILE="Makefile"
if [ ! -f "$MAKEFILE" ]; then
    echo "ERROR: $MAKEFILE 不存在，请先在工程根目录运行 qmake CONFIG+=rk3588"
    exit 1
fi

echo "=== 备份原Makefile ==="
cp "$MAKEFILE" "${MAKEFILE}.bak.$(date +%s)"

# ------------------------------------------------------------------
# 修复1：给 moc 编译参数强制添加 -DQ_MOC_RUN，激活头文件隔离
# ------------------------------------------------------------------
echo ""
echo "=== [修复1] 注入 -DQ_MOC_RUN 到 moc 命令行 ==="

if grep -q "MOC_FIX_DQ_MOC_RUN" "$MAKEFILE"; then
    echo "SKIP: -DQ_MOC_RUN 已存在"
else
    # 方案A：优先追加到 MOCFLAGS 变量
    if grep -q "^MOCFLAGS" "$MAKEFILE"; then
        sed -i '/^MOCFLAGS/s/$/ -DQ_MOC_RUN/' "$MAKEFILE"
        echo "OK: MOCFLAGS 已追加 -DQ_MOC_RUN"
    # 方案B：追加到 QMAKE_MOC_OPTIONS 变量
    elif grep -q "QMAKE_MOC_OPTIONS" "$MAKEFILE"; then
        sed -i '/QMAKE_MOC_OPTIONS/s/$/ -DQ_MOC_RUN/' "$MAKEFILE"
        echo "OK: QMAKE_MOC_OPTIONS 已追加 -DQ_MOC_RUN"
    # 方案C：在所有 moc 命令行中注入（暴力但可靠）
    else
        echo "INFO: 未找到 MOCFLAGS/QMAKE_MOC_OPTIONS，在所有 moc 调用行注入"
        sed -i '/\$(MOC)\|moc /{/DQ_MOC_RUN/!s|\(.*\$([^)]*MOC[^)]*)\)|\1 -DQ_MOC_RUN|g}' "$MAKEFILE"
        sed -i '/\$(MOC)\|moc /{/DQ_MOC_RUN/!s|\(moc \)|moc -DQ_MOC_RUN |g}' "$MAKEFILE"
        echo "OK: moc 命令行已注入 -DQ_MOC_RUN"
    fi
    # 标记已修复
    echo "# MOC_FIX_DQ_MOC_RUN: moc 已强制定义 Q_MOC_RUN，激活头文件 #ifndef 隔离" >> "$MAKEFILE"
fi

# 验证
echo "验证:"
grep -n "DQ_MOC_RUN\|MOC_FIX_DQ" "$MAKEFILE" | head -3

# ------------------------------------------------------------------
# 修复2：override 强制过滤所有变量中的 x86_64 / C++ 标准库路径
# ------------------------------------------------------------------
echo ""
echo "=== [修复2] 添加 override filter-out 强制过滤 ==="

if grep -q "OVERRIDE_FILTER_GUARD" "$MAKEFILE"; then
    echo "SKIP: override filter-out 已存在"
else
    # 在文件末尾追加 override 语句（override 可覆盖之前所有定义）
    cat >> "$MAKEFILE" << 'FILTER_EOF'

# ==== OVERRIDE_FILTER_GUARD: 强制剔除所有x86_64/C++标准库路径 ====
# 根因：qmake 交叉编译时混入宿主 x86_64 架构路径，
#       散落在 INCPATH/CXXFLAGS/MOC_INCLUDE/MOCFLAGS 等多个变量中。
# 机制：override + filter-out 覆盖所有变量定义，无条件剔除匹配路径。
override INCPATH       := $(filter-out %x86_64%,$(INCPATH))
override INCPATH       := $(filter-out %/c++/11 %/c++/11/backward %/c++/12 %/c++/12/backward %/gcc/x86_64%,$(INCPATH))
override CXXFLAGS      := $(filter-out %x86_64%,$(CXXFLAGS))
override CXXFLAGS      := $(filter-out %/c++/11 %/c++/11/backward %/c++/12 %/c++/12/backward %/gcc/x86_64%,$(CXXFLAGS))
override CFLAGS        := $(filter-out %x86_64%,$(CFLAGS))
override CFLAGS        := $(filter-out %/c++/11 %/c++/11/backward %/c++/12 %/c++/12/backward %/gcc/x86_64%,$(CFLAGS))
override QMAKE_CXXFLAGS:= $(filter-out %x86_64%,$(QMAKE_CXXFLAGS))
override QMAKE_CXXFLAGS:= $(filter-out %/c++/11 %/c++/11/backward %/c++/12 %/c++/12/backward %/gcc/x86_64%,$(QMAKE_CXXFLAGS))
# MOC 专用变量（可能命名为 MOC_INCLUDE 或 MOC_INCPATH）
override MOC_INCLUDE   := $(filter-out %x86_64%,$(MOC_INCLUDE))
override MOC_INCLUDE   := $(filter-out %/c++/11 %/c++/11/backward %/c++/12 %/c++/12/backward %/gcc/x86_64%,$(MOC_INCLUDE))
override MOC_INCPATH   := $(filter-out %x86_64%,$(MOC_INCPATH))
override MOC_INCPATH   := $(filter-out %/c++/11 %/c++/11/backward %/c++/12 %/c++/12/backward %/gcc/x86_64%,$(MOC_INCPATH))
override MOCFLAGS      := $(filter-out %x86_64%,$(MOCFLAGS))
override MOCFLAGS      := $(filter-out %/c++/11 %/c++/11/backward %/c++/12 %/c++/12/backward %/gcc/x86_64%,$(MOCFLAGS))
FILTER_EOF
    echo "OK: override filter-out 已追加到 Makefile 末尾"
fi

# ------------------------------------------------------------------
# 最终验证
# ------------------------------------------------------------------
echo ""
echo "========================================="
echo " 三重修复已应用："
echo "   1. moc -DQ_MOC_RUN          → 激活头文件宏隔离"
echo "   2. override filter-out      → 暴力剔除 x86_64 路径"
echo "   3. 头文件 #ifndef Q_MOC_RUN → 阻止 moc 展开 std 头文件"
echo "========================================="
echo ""
echo "备份文件: ${MAKEFILE}.bak.*"
echo ""
echo "运行: make clean && make"
