#ifndef IMAGE_UTILS_H
#define IMAGE_UTILS_H

#include <stdint.h>
// [FIX] 新版 librga 仅保留 im2d.h，已移除 <rga/RgaApi.h> 和 <rga.h>。
//       用 RK3588_PLATFORM && !MOCK_MODE 双宏守卫，x86 不引入 RGA 头文件。
#if defined(RK3588_PLATFORM) && !defined(MOCK_MODE)
#include <cstddef>   // [FIX] 补充 NULL 宏定义，消除 RGA 系统头编译错误
#include <im2d.h>
#else
// [FIX] Mock 模式下 im2d.h 不可用，但 image_utils.cpp 的 stub 函数签名
//       仍需 rga_buffer_handle_t 类型（仅作未命名参数）。此处 typedef int
//       作为占位类型，保证 x86 编译通过，不影响任何运行时行为。
typedef int rga_buffer_handle_t;
#endif

// 图像像素格式枚举
typedef enum {
    IMAGE_FORMAT_RGB_888 = 0,
    IMAGE_FORMAT_BGR_888,
    IMAGE_FORMAT_NV12,
    IMAGE_FORMAT_NV21,
    IMAGE_FORMAT_BGRA_8888,
    IMAGE_FORMAT_RGBA_8888,
} image_format_t;

// 图像缓冲结构体
typedef struct {
    uint8_t* virt_addr;   // 虚拟地址指针
    int fd;                // DMA文件描述符（普通内存设为-1）
    int width;             // 图像宽度
    int height;            // 图像高度
    image_format_t format; // 像素格式
    int size;              // 总字节数
} image_buffer_t;

/**
 * @brief RGA硬件缩放
 */
int rga_resize(image_buffer_t* src, image_buffer_t* dst, float scale);

/**
 * @brief RGA硬件格式转换
 */
int rga_format_convert(image_buffer_t* src, image_buffer_t* dst);

/**
 * @brief Letterbox预处理（保持宽高比缩放+边缘填充，RGA硬件加速）
 * @param src 源图像
 * @param dst 目标图像（需预先分配内存、设置宽高格式）
 * @param target_w 目标宽度
 * @param target_h 目标高度
 * @param pad_value 填充灰度值
 * @param scale_out 输出实际缩放比例（可选，传NULL不返回）
 * @param pad_x_out 输出X方向填充偏移（可选，传NULL不返回）
 * @param pad_y_out 输出Y方向填充偏移（可选，传NULL不返回）
 * @return 0成功，负数失败
 */
int letterbox_preprocess(image_buffer_t* src, image_buffer_t* dst,
                         int target_w, int target_h, uint8_t pad_value,
                         float* scale_out, int* pad_x_out, int* pad_y_out);

// [FIX] letterbox_preprocess_from_rga 依赖 rga_buffer_handle_t（im2d.h 定义），
//       用 RK3588_PLATFORM && !MOCK_MODE 双宏守卫，x86 Mock 模式不暴露此声明，
//       避免编译期找不到 rga_buffer_handle_t 类型。
#if defined(RK3588_PLATFORM) && !defined(MOCK_MODE)
/**
 * @brief 从RGA句柄直接进行Letterbox预处理（优化相机帧处理）
 * @note 仅 RK3588 真机有效；x86 Mock 模式下此函数不可用，编译期隐藏声明。
 */
int letterbox_preprocess_from_rga(rga_buffer_handle_t src_hdl, int src_w, int src_h,
                                  image_buffer_t* dst, int target_w, int target_h,
                                  uint8_t pad_value, float* scale_out,
                                  int* pad_x_out, int* pad_y_out);
#endif // RK3588_PLATFORM && !MOCK_MODE

#endif // IMAGE_UTILS_H