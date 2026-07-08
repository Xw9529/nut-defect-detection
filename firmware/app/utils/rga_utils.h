#ifndef RGA_UTILS_H
#define RGA_UTILS_H

#include <cstdint>
#include <cstddef>

// 图像格式枚举（RGA硬件支持的子集）
enum class RgaFormat {
    RGB888 = 0,
    BGR888,
    RGBA8888,
    NV12,       // YUV420 semi-planar（摄像头常用）
    YUYV,       // YUV422 packed（USB摄像头 YUYV 格式）
};

// 图像缓冲区描述
struct RgaImage {
    uint8_t* data   = nullptr;   // 虚拟地址
    int      width  = 0;
    int      height = 0;
    int      stride = 0;         // 行跨度（字节），0表示自动=width*bpp
    RgaFormat format = RgaFormat::RGB888;
    int      fd     = -1;        // DMA-BUF fd（零拷贝），-1表示无
};

// RGA ROI区域描述
struct RgaRect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
};

// ====================== RGA 硬件加速统一接口 ======================
// ARM RK3588: 调用 librga (imresize/imcvtcolor) 硬件加速
// x86       : 自动降级为 OpenCV CPU 实现，接口完全一致

class RgaUtils {
public:
    // 初始化RGA（ARM加载驱动，x86无操作）
    // 返回 true 表示可用，false 表示不可用（应降级CPU）
    static bool init();

    // 释放RGA资源
    static void release();

    // 检查RGA硬件是否可用
    static bool isAvailable();

    // 图像缩放（双线性插值）
    // 返回 true 成功
    static bool resize(const RgaImage& src, RgaImage& dst);

    // 颜色格式转换
    // 支持: NV12↔RGB, YUYV↔RGB, BGR↔RGB 等
    static bool cvtColor(const RgaImage& src, RgaImage& dst, RgaFormat dstFormat);

    // 裁剪 + 缩放（合并为一次RGA操作，减少内存拷贝）
    // roi: 源图像中的裁剪区域
    static bool cropResize(const RgaImage& src, RgaImage& dst, const RgaRect& roi);

    // 填充纯色到目标图像
    static bool fill(RgaImage& dst, uint8_t r, uint8_t g, uint8_t b);

private:
    static bool s_available;
    static bool s_initialized;
};

#endif // RGA_UTILS_H
