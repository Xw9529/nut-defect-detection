#ifndef RKNN_APP_CONTEXT_H
#define RKNN_APP_CONTEXT_H

#include <rknn_api.h>
#include <stdint.h>

// RKNN 应用上下文结构体实现，核心逻辑在 yolov8.cpp 中
// DMA缓冲结构体（兼容RV系列带CMA的平台，RK3588可选）
typedef struct {
    int dma_buf_fd;
    void* dma_buf_virt_addr;
    int size;
} dma_buf_t;

// RKNN应用上下文，保存模型句柄、输入输出属性等
typedef struct {
    rknn_context ctx;              // RKNN核心句柄
    int input_num;                  // 输入节点数量
    int output_num;                 // 输出节点数量
    rknn_tensor_attr* input_attrs; // 输入节点属性数组
    rknn_tensor_attr* output_attrs;// 输出节点属性数组
    dma_buf_t img_dma_buf;         // 输入图像DMA缓冲（可选）
} rknn_app_context_t;

#endif // RKNN_APP_CONTEXT_H