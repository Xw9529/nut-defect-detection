# DefectDetectionUI2 — 竞赛交付文档

## A. 环境说明

| 项目 | 详情 |
|------|------|
| 硬件 | 瑞芯微 RK3588 开发板 (8核 ARM Cortex-A76/A55 + NPU) |
| OS | ARM64 Ubuntu 20.04/22.04 |
| 编译 | **开发板本地编译** (qmake + make)，无需 chroot 交叉编译 |
| Qt 版本 | Qt 5.15 (qt5-qmake qtbase5-dev) |
| 推理引擎 | RKNN Toolkit 2 (librknnrt.so) |
| 图像加速 | RGA 2D (librga.so + im2d.h) |
| 摄像头 | USB UVC (V4L2 + YUYV → RGA 转 RGB) |
| 显示 | linuxfb (Framebuffer) 或 eglfs (Mali GPU) 自适应 |

### 依赖安装 (首次)

```bash
sudo apt install -y qt5-qmake qtbase5-dev libqt5sql5-sqlite \
    libqt5serialport5-dev libopencv-dev libgpiod-dev build-essential
# 修复P1-10：添加libqt5serialport5-dev，.pro文件QT+=serialport依赖此包
# RKNN SDK / RGA SDK 需从瑞芯微官方获取并安装到 /usr/include/ 和 /usr/lib/
```

---

## 脚本索引 (全部已标准化注释头)

| 脚本 | 功能 | 用法 |
|------|------|------|
| `build_local.sh` | 本地编译 | `bash scripts/build_local.sh [--clean]` |
| `deploy_local.sh` | 本地部署 | `sudo -E bash scripts/deploy_local.sh` |
| `run_all.sh` | 10项验收 | `sudo -E bash scripts/run_all.sh [test]` |
| `demo_fault.sh` | 故障演示 | `sudo -E bash scripts/demo_fault.sh <1\|2\|3>` |
| `healthcheck.sh` | 健康自检 | `bash scripts/healthcheck.sh [--prom] [--strict]` |
| `mem_monitor.sh` | 24h内存监控 | `bash scripts/mem_monitor.sh [间隔秒] [时长秒] [--with-prom]` |
| `stability_72h.sh` | 72h稳定性 | `bash scripts/stability_72h.sh` |
| `disk_growth_check.sh` | 磁盘增长检查 | `bash scripts/disk_growth_check.sh` |
| `check_stress.sh` | 压测状态查询 | `bash scripts/check_stress.sh` |
| `stop_stress.sh` | 压测停止 | `bash scripts/stop_stress.sh` |
| `env_check.sh` | 环境依赖检查 | `bash scripts/env_check.sh` |
| `env_setup.sh` | 环境初始化 | `sudo bash scripts/env_setup.sh` |
| `log_rotate.sh` | 日志自动轮转 | crontab 定时触发 |

> 所有脚本头部已统一标注：功能说明、适配硬件 (RK3588 ARM64)、执行示例、竞赛版本标识 (v2.0)。
> 旧交叉编译/chroot 脚本 (build_rk3588.sh / build_rk3588_chroot.sh / chroot_install_qt_deps.sh / deploy.sh / fix_makefile.sh) 已标记 `[DEPRECATED]`。

## B. 一键操作流程

### B.1 编译

```bash
cd /path/to/DefectDetectionSystem
bash scripts/build_local.sh              # 增量编译
bash scripts/build_local.sh --clean      # 纯净编译 (验收推荐)
# ARM输出: bin/rk3588/DefectDetectionUI2 (ARM aarch64 ELF)
# 修复P1-11：x86_64自动开启Mock模式(CONFIG+=mock)，输出到build_rk3588/DefectDetectionUI2
```

### B.2 部署

```bash
sudo -E bash scripts/deploy_local.sh
# 自动完成: 文件复制 → systemd 服务安装 → crontab 配置 → 服务启动
# 部署路径: /opt/defect-detection/
```

### B.3 全量验收 (编译+部署+10项测试)

```bash
sudo -E bash scripts/run_all.sh          # --clean 纯净编译 + 部署 + 10项验收
```

### B.4 全量验收 + 压力测试

```bash
sudo -E bash scripts/run_all.sh test
```

---

## C. 评委现场10项验收演示指令

> **前提**: 程序已通过 `sudo -E bash scripts/run_all.sh` 部署并启动。

### 第1项: 编译零错误 ✅

```bash
bash scripts/build_local.sh 2>&1 | grep -c "error:"
```
**期望**: `0`

### 第2项: 服务自启 ✅

```bash
pidof DefectDetectionUI2
systemctl status defect-detection | head -5
```
**期望**: PID 非空，服务状态 `active (running)`

### 第3项: 摄像头画面 ✅

```bash
journalctl -u defect-detection --since "2min ago" | grep -E "初始化完成|分辨率"
```
**期望**: 显示 `分辨率 1280x720，格式 YUYV`

### 第4项: NPU 推理 ✅

```bash
journalctl -u defect-detection --since "2min ago" | grep "模型加载完成"
```
**期望**: `输入尺寸: 640x640，NPU核心: 3`

### 第5项: 缺陷检测 + 数据库 ✅

```bash
sqlite3 /opt/defect-detection/defect_data.db "SELECT COUNT(*) AS total FROM defect_records;"
sqlite3 /opt/defect-detection/defect_data.db "SELECT timestamp,class_name,confidence FROM defect_records ORDER BY id DESC LIMIT 5;"
```
**期望**: 有记录，显示缺陷类型和置信度

### 第6项: 崩溃自动恢复 ✅

```bash
# kill 进程
sudo kill -9 $(pidof DefectDetectionUI2)
# 等待 5 秒
sleep 6
# 验证自动重启
pidof DefectDetectionUI2 && echo "已自动重启" || echo "未重启"
```
**期望**: 5秒内自动重启，PID 变化

### 第7项: 内存稳定 ✅

```bash
ps -p $(pidof DefectDetectionUI2) -o pid,rss,vsz,pcpu,etime=
```
**期望**: RSS 在 300-600MB 区间

### 第8项: 磁盘控制 ✅

```bash
du -sh /opt/defect-detection/defect_images/
du -sh /opt/defect-detection/logs/
```
**期望**: `defect_images/` ≤ 800MB, `logs/` ≤ 100MB

### 第9项: NPU 缺失容错 ✅

```bash
# 临时屏蔽 NPU (RK3588 DRM节点)
sudo mv /dev/dri/renderD129 /dev/dri/renderD129.bak
# 尝试启动
sudo /opt/defect-detection/start.sh
# 恢复
sudo mv /dev/dri/renderD129.bak /dev/dri/renderD129
```
**期望**: 输出 `[FATAL] NPU驱动未加载，拒绝启动`，exit code 1，**不闪退**

### 第10项: 配置缺失容错 ✅

```bash
# 临时重命名配置
sudo mv /opt/defect-detection/config/system_config.ini /tmp/
# 重启服务
sudo systemctl restart defect-detection
sleep 4
# 验证程序仍在运行
pidof DefectDetectionUI2 && echo "容错生效" || echo "容错失败"
# 恢复
sudo mv /tmp/system_config.ini /opt/defect-detection/config/
```
**期望**: 程序使用默认参数继续运行，**不闪退**

---

## D. 3个故障模拟演示（一键脚本）

> **推荐使用 `demo_fault.sh` 一键演示，自动完成备份 → 演示 → 恢复全流程。**

```bash
# 演示1: NPU硬件缺失容错 (自动备份/恢复 /dev/dri/renderD129)
sudo -E bash scripts/demo_fault.sh 1

# 演示2: 进程崩溃自动重启 (kill -9 → 验证 systemd 自动拉起)
sudo -E bash scripts/demo_fault.sh 2

# 演示3: 配置文件丢失容错 (重命名 config → 默认参数运行 → 还原)
sudo -E bash scripts/demo_fault.sh 3
```

### D.1 进程崩溃自启（手动版）

```bash
PID_BEFORE=$(pidof DefectDetectionUI2)
echo "当前 PID: $PID_BEFORE"
sudo kill -9 $PID_BEFORE
sleep 6
PID_AFTER=$(pidof DefectDetectionUI2)
[ "$PID_BEFORE" != "$PID_AFTER" ] && echo "✅ 自动重启成功" || echo "❌ 失败"
```

### D.2 无 NPU 硬件容错（手动版）

```bash
sudo mv /dev/dri/renderD129 /dev/dri/renderD129.bak
sudo /opt/defect-detection/start.sh  # 输出: [FATAL] NPU驱动未加载！
sudo mv /dev/dri/renderD129.bak /dev/dri/renderD129
sudo systemctl restart defect-detection
```

### D.3 配置文件丢失容错（手动版）

```bash
sudo mv /opt/defect-detection/config/system_config.ini /tmp/
sudo systemctl restart defect-detection
sleep 4
journalctl -u defect-detection --since "10s ago" | grep -iE "默认|Config"
sudo mv /tmp/system_config.ini /opt/defect-detection/config/
sudo systemctl restart defect-detection
```

---

## E. 24h稳定性验证 + Prometheus可视化

### E.1 启动压力测试 (后台不受终端断开影响)

```bash
cd /opt/defect-detection/scripts
setsid bash mem_monitor.sh --with-prom </dev/null &>/dev/null &
setsid bash stability_72h.sh </dev/null &>/dev/null &
```

### E.2 查看压测状态

```bash
bash /opt/defect-detection/scripts/check_stress.sh
```

### E.3 停止压测

```bash
bash /opt/defect-detection/scripts/stop_stress.sh
```

### E.4 查看24h内存报表

```bash
tail -20 /opt/defect-detection/logs/mem_monitor_*.csv
# RSS稳定在300-600MB、无LEAK_TREND标记 → 通过
```

### E.5 查看72h稳定性日志

```bash
tail /opt/defect-detection/logs/stability_72h_*.log
# 崩溃0次 + 致命日志0条 → 通过
```

### E.6 Prometheus 指标可视化

```bash
# 指标文件
cat /opt/defect-detection/metrics/defect_detection.prom

# 若已部署 node_exporter:
curl -s localhost:9100/metrics | grep defect_
```

---

## 验收清单快速参考

| # | 验收项 | 命令 | 标准 |
|---|--------|------|------|
| 1 | 编译 | `grep -c error build.log` | 0 |
| 2 | 启动 | `pidof DefectDetectionUI2` | 非空 |
| 3 | 摄像头 | `journalctl \| grep 初始化完成` | 分辨率1280x720 |
| 4 | NPU推理 | `journalctl \| grep 模型加载完成` | 640x640 NPU=3 |
| 5 | 缺陷检测 | `sqlite3 ... "SELECT COUNT(*)"` | >0 |
| 6 | 崩溃恢复 | `kill -9; sleep 6; pidof` | 新PID |
| 7 | 内存稳定 | `ps -o rss=` | 300-600MB |
| 8 | 磁盘控制 | `du -sm defect_images/` | ≤800MB |
| 9 | NPU容错 | `mv /dev/dri/renderD129; start.sh` | exit 1 + 提示 |
| 10 | 配置容错 | `mv config; restart; pidof` | 不闪退 |
