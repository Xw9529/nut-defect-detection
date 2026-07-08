# DefectDetectionSystem - 基于RK3588的工业缺陷检测系统

## 项目简介
基于瑞芯微RK3588平台与YOLOv8模型的实时工业缺陷检测系统，集成STM32 MCU外设控制（光源/舵机/传感器/声光报警），采用Qt5 UI实现监控、历史回溯与参数配置。

## 目录结构

```
├── firmware/              嵌入式固件代码
│   ├── app/               RK3588 主应用层 C++ 源码
│   │   ├── common/        公共数据结构与工具
│   │   ├── engine/        RKNN 推理引擎封装 & YOLOv8 后处理
│   │   ├── threads/       多线程流水线（采集/预处理/推理/后处理）
│   │   ├── ui/            Qt5 UI 界面
│   │   └── utils/         外设控制/日志/数据库/看门狗等工具
│   ├── config/            系统运行配置文件
│   ├── mcu_firmware/      STM32F103C8T6 外设固件（自研源码）
│   └── scripts/           编译/部署/运维脚本
├── rknn_tools/            模型转换与测试工具
│   ├── best_final_int8.rknn  INT8 量化 RKNN 模型
│   ├── benchmark.sh        帧率/性能基准测试
│   ├── full_link_test.sh   全链路功能测试
│   └── demo_*.sh           功能演示脚本集
├── hardware/              硬件资料
│   ├── BOM_物料清单.md
│   ├── 硬件接线手册.md
│   └── 原理图分模块设计指引.md
├── docs/                  参赛文档
│   ├── 系统设计文档.md
│   ├── 算法原理说明.md
│   ├── 创新点总结.md
│   ├── 性能测试报告.md
│   ├── 答辩核心要点与问答预案.md
│   └── ...（共30+份参赛文档）
├── assets/                [可补充] 系统实物图/效果截图/演示动图
├── algorithm/             [可补充] 数据集预处理/数据增强脚本
├── 版本说明.txt
├── 项目使用说明.txt
└── README.md
```

## 硬件平台
- **主控**: RK3588 (ARM Linux, Qt 5, RKNN Runtime)
- **协处理**: STM32F103C8T6 (外设控制: LED/蜂鸣器/舵机分拣/光电传感器/光源)
- **摄像头**: MIPI CSI / USB Camera
- **通信**: UART (RK3588 ↔ STM32)

## 快速开始
参见 `docs/环境搭建指南.md` 与 `docs/赛前部署全流程手册.md`

## 版本
v2.0 — 竞赛参赛版本
