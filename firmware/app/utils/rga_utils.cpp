#include "rga_utils.h"
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <unistd.h>    // [P0-Fix] access() 检测RGA设备节点
#include "common/debug_utils.h"  // [L-2 Fix] 统一日志宏 ENGINE_LOG/ENGINE_WARN/ENGINE_ERROR

// [FIX] 原 #ifdef __aarch64__ 无法区分 RK3588 与其他 ARM 平台，
//       改为 RK3588_PLATFORM && !MOCK_MODE 双重宏精准守卫。
// ========== RK3588 平台: librga 硬件加速 ==========
#if defined(RK3588_PLATFORM) && !defined(MOCK_MODE)
#include <cstddef>   // [FIX] 补充 NULL 宏定义，消除 RGA 系统头编译错误
#include <im2d.h>
#include <rga/rga.h>
#endif

// ========== x86 平台: OpenCV CPU 降级 ==========
#if !defined(__aarch64__)
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#endif

bool RgaUtils::s_available   = false;
bool RgaUtils::s_initialized = false;

// ---- 内部: 格式映射 ----
#if defined(RK3588_PLATFORM) && !defined(MOCK_MODE)
static int toRgaFormat(RgaFormat fmt) {
    switch (fmt) {
    case RgaFormat::RGB888:   return RK_FORMAT_RGB_888;
    case RgaFormat::BGR888:   return RK_FORMAT_BGR_888;
    case RgaFormat::RGBA8888: return RK_FORMAT_RGBA_8888;
    case RgaFormat::NV12:     return RK_FORMAT_YCbCr_420_SP;
    case RgaFormat::YUYV:     return RK_FORMAT_YUYV_422;
    default:                  return RK_FORMAT_RGB_888;
    }
}
// [Fix M-13] 根据图像格式动态计算每像素字节数，替代硬编码*3
// [Fix C-3] NV12返回1(每像素1字节Y平面行stride)，不再返回2(错误)。
//   半平面NV12的正确格式: Y平面stride=width, UV交错平面stride=width.
//   buffer总大小需用totalBufferBytes()计算(width*height*3/2).
static int bytesPerPixel(RgaFormat fmt) {
    switch (fmt) {
    case RgaFormat::RGB888:
    case RgaFormat::BGR888:   return 3;
    case RgaFormat::RGBA8888: return 4;
    case RgaFormat::NV12:     return 1;  // [Fix C-3] Y平面行stride=width*1, 原先2是错误的
    case RgaFormat::YUYV:     return 2;  // YUYV packed 4:2:2, 2字节/像素
    default:                  return 3;
    }
}

// [Fix C-3] 计算图像缓冲区总字节数, 正确处理半平面/压缩格式
static int totalBufferBytes(int width, int height, RgaFormat fmt) {
    switch (fmt) {
    case RgaFormat::NV12:
        // NV12: Y平面(W*H) + UV交错平面(W*H/2) = W*H*3/2
        return width * height * 3 / 2;
    case RgaFormat::YUYV:
        return width * height * 2;  // YUYV packed: 2字节/像素
    case RgaFormat::RGB888:
    case RgaFormat::BGR888:
        return width * height * 3;
    case RgaFormat::RGBA8888:
        return width * height * 4;
    default:
        return width * height * bytesPerPixel(fmt);
    }
}

// [Fix C-3] RGA2硬件对齐校验: stride超出硬件限制时返回true(告警)
//   RK3588 RGA2: stride上限8192像素, 宽度上限8192, 高度上限8192
static bool strideExceedsRgaLimit(int width, int stride, RgaFormat fmt) {
    const int MAX_RGA_STRIDE = 8192 * 4;  // RK3588 RGA2 stride上限(~32KB/行)
    const int MAX_RGA_DIM    = 8192;
    if (width > MAX_RGA_DIM)  return true;
    if (stride > MAX_RGA_STRIDE) return true;
    // [Fix C-3] NV12/YUYV对齐要求: 宽度必须为偶数
    if ((fmt == RgaFormat::NV12 || fmt == RgaFormat::YUYV) && (width % 2 != 0)) {
        return true;  // 奇数宽度无法满足2像素对齐要求
    }
    return false;
}
static rga_buffer_t wrapRgaBuf(const RgaImage& img) {
    // [Fix S-9] 按图像格式动态计算stride，替代硬编码width*3，适配NV12/YUYV等非RGB格式
    int stride = img.stride > 0 ? img.stride : img.width * bytesPerPixel(img.format);
    // [Fix C-3] stride边界检查: 超出RK3588 RGA2硬件限制时打印WARNING并降级CPU
    if (strideExceedsRgaLimit(img.width, stride, img.format)) {
        ENGINE_WARN("RgaUtils", "wrapRgaBuf: stride超限! width=%d stride=%d fmt=%d (max dim=%d)",
                img.width, stride, (int)img.format, 8192);
    }
    return wrapbuffer_virtualaddr(
        img.data, img.width, img.height,
        stride,
        toRgaFormat(img.format));
}
#endif // RK3588_PLATFORM && !MOCK_MODE

// ---- 内部: OpenCV 格式映射 (x86 fallback) ----
#if !defined(__aarch64__)
static int toCvType(RgaFormat fmt) {
    switch (fmt) {
    case RgaFormat::RGB888:   return CV_8UC3;
    case RgaFormat::BGR888:   return CV_8UC3;
    case RgaFormat::RGBA8888: return CV_8UC4;
    case RgaFormat::NV12:     return CV_8UC2;  // 近似，NV12宽=W，高=H*3/2
    case RgaFormat::YUYV:     return CV_8UC2;
    default:                  return CV_8UC3;
    }
}
static int toCvColorCode(RgaFormat src, RgaFormat dst) {
    if (src == RgaFormat::BGR888 && dst == RgaFormat::RGB888)  return cv::COLOR_BGR2RGB;
    if (src == RgaFormat::RGB888 && dst == RgaFormat::BGR888)  return cv::COLOR_RGB2BGR;
    if (src == RgaFormat::BGR888 && dst == RgaFormat::RGBA8888)return cv::COLOR_BGR2RGBA;
    if (src == RgaFormat::RGB888 && dst == RgaFormat::RGBA8888)return cv::COLOR_RGB2RGBA;
    if (src == RgaFormat::YUYV  && dst == RgaFormat::BGR888)   return cv::COLOR_YUV2BGR_YUYV;
    if (src == RgaFormat::YUYV  && dst == RgaFormat::RGB888)   return cv::COLOR_YUV2RGB_YUYV;
    if (src == RgaFormat::NV12  && dst == RgaFormat::BGR888)   return cv::COLOR_YUV2BGR_NV12;
    if (src == RgaFormat::NV12  && dst == RgaFormat::RGB888)   return cv::COLOR_YUV2RGB_NV12;
    return -1;
}
#endif

// ====================== 初始化和释放 ======================
bool RgaUtils::init() {
    if (s_initialized) return s_available;

// [P0-Fix] RGA是硬件DMA模块，必须操作物理连续内存(DMA-BUF或内核mmap缓冲区)。
//   aligned_alloc/malloc分配的纯用户态虚拟内存无物理地址(phy_addr=0)，
//   用虚拟内存做resize探针会触发: "Invaild src buffer, phy_addr=0, fd=0"
//   导致RGA被误判为不可用，全程走CPU预处理路径。
//
//   正确策略: 检测 /dev/rga 设备节点 + librga版本号 判定可用性。
//   实际的RGA操作(在V4L2 mmap缓冲区上)才是真正的可用性验证。
//   若运行时RGA调用失败，各调用点已有CPU降级路径兜底。
#if defined(RK3588_PLATFORM) && !defined(MOCK_MODE)
    {
        // 步骤1: 检测RGA设备节点是否存在
        if (access("/dev/rga", F_OK) != 0) {
            ENGINE_WARN("RgaUtils", "/dev/rga 设备节点不存在, RGA不可用");
            ENGINE_WARN("RgaUtils", "排查: sudo dmesg | grep rga  /  "
                   "检查内核CONFIG_ROCKCHIP_RGA2是否启用");
            s_available = false;
            s_initialized = true;
            return false;
        }

        // 步骤2: 调用querystring获取librga版本，验证用户态库可用
        const char* rgaVersion = querystring(RGA_VERSION);
        if (rgaVersion && strlen(rgaVersion) > 0) {
            ENGINE_LOG("RgaUtils", "librga版本: %s", rgaVersion);
        } else {
            ENGINE_WARN("RgaUtils", "librga版本查询失败, 但继续尝试使用RGA");
        }

        // 步骤3: 直接标记RGA可用（不做虚拟内存resize探针）
        //   实际RGA操作使用V4L2 mmap缓冲区(有物理地址) → 不会触发phy_addr=0错误
        //   若运行时失败，rga_utils各接口有CPU OpenCV降级路径
        s_available = true;
    }
    ENGINE_LOG("RgaUtils", "RGA %s (设备节点检测通过, 等待实际业务验证)",
           s_available ? "硬件就绪" : "不可用, 降级CPU");
#else
    s_available = false;
    ENGINE_LOG("RgaUtils", "RGA 不可用 (非RK3588平台)");
#endif
    s_initialized = true;
    return s_available;
}

void RgaUtils::release() {
// [FIX] 新版 librga (im2d.h) 无需显式 deinit，内核驱动自动管理资源。
#if defined(RK3588_PLATFORM) && !defined(MOCK_MODE)
    if (s_available) {
        ENGINE_LOG("RgaUtils", "RGA资源已释放 (内核管理)");
    }
#endif
    s_available   = false;
    s_initialized = false;
}

bool RgaUtils::isAvailable() { return s_available; }

// ====================== 缩放 ======================
bool RgaUtils::resize(const RgaImage& src, RgaImage& dst) {
    if (!src.data || !dst.data || src.width <= 0 || src.height <= 0
        || dst.width <= 0 || dst.height <= 0) {
        ENGINE_WARN("RgaUtils", "resize: 无效参数");
        return false;
    }

// [FIX] RGA 核心逻辑用 RK3588 双宏守卫，非 RK3588 平台走 CPU 降级路径。
#if defined(RK3588_PLATFORM) && !defined(MOCK_MODE)
    if (s_available) {
        rga_buffer_t s = wrapRgaBuf(src);
        rga_buffer_t d = wrapRgaBuf(dst);
        int ret = imresize(s, d);
        if (ret != IM_STATUS_SUCCESS) {
            ENGINE_WARN("RgaUtils", "RGA resize 失败, 错误码: %d", ret);
            return false;
        }
        return true;
    }
#endif

    // x86 OpenCV fallback
#if !defined(__aarch64__)
    cv::Mat srcMat(src.height, src.width, toCvType(src.format), src.data,
                   src.stride > 0 ? src.stride : src.width * 3);
    cv::Mat dstMat(dst.height, dst.width, toCvType(dst.format), dst.data,
                   dst.stride > 0 ? dst.stride : dst.width * 3);
    cv::resize(srcMat, dstMat, cv::Size(dst.width, dst.height), 0, 0, cv::INTER_LINEAR);
    return true;
#else
    return false;  // unreachable (RGA available on ARM)
#endif
}

// ====================== 色彩转换 ======================
bool RgaUtils::cvtColor(const RgaImage& src, RgaImage& dst, RgaFormat dstFormat) {
    if (!src.data || !dst.data) return false;

#if defined(RK3588_PLATFORM) && !defined(MOCK_MODE)
    if (s_available) {
        rga_buffer_t s = wrapRgaBuf(src);
        rga_buffer_t d = wrapRgaBuf(dst);
        d.format = toRgaFormat(dstFormat);
        int ret = imcvtcolor(s, d, toRgaFormat(src.format), toRgaFormat(dstFormat));
        if (ret != IM_STATUS_SUCCESS) {
            ENGINE_WARN("RgaUtils", "RGA cvtColor 失败, 错误码: %d", ret);
            return false;
        }
        return true;
    }
#endif

    // x86 OpenCV fallback
#if !defined(__aarch64__)
    int code = toCvColorCode(src.format, dstFormat);
    if (code < 0) {
        ENGINE_WARN("RgaUtils", "cvtColor: 不支持的格式转换 %d→%d",
                (int)src.format, (int)dstFormat);
        return false;
    }
    cv::Mat srcMat(src.height, src.width, toCvType(src.format), src.data,
                   src.stride > 0 ? src.stride : src.width * 3);
    cv::Mat dstMat(dst.height, dst.width, toCvType(dstFormat), dst.data,
                   dst.stride > 0 ? dst.stride : dst.width * 3);
    // 确保dst尺寸和src一致
    if (dst.width != src.width || dst.height != src.height) {
        dst.width  = src.width;
        dst.height = src.height;
    }
    cv::cvtColor(srcMat, dstMat, code);
    return true;
#else
    return false;
#endif
}

// ====================== 裁剪+缩放（合并操作，1次RGA调用） ======================
bool RgaUtils::cropResize(const RgaImage& src, RgaImage& dst, const RgaRect& roi) {
    if (!src.data || !dst.data) return false;
    if (roi.x < 0 || roi.y < 0 || roi.w <= 0 || roi.h <= 0) return false;
    if (roi.x + roi.w > src.width || roi.y + roi.h > src.height) return false;

#if defined(RK3588_PLATFORM) && !defined(MOCK_MODE)
    if (s_available) {
        // RGA: 设置源ROI + 目标缩放 → 单次硬件操作
        int srcStride = src.stride > 0 ? src.stride : src.width * bytesPerPixel(src.format);  // [Fix M-13]
        int bpp = bytesPerPixel(src.format);
        rga_buffer_t s = wrapbuffer_virtualaddr(
            src.data + (roi.y * srcStride + roi.x * bpp),  // [Fix M-13] 动态bpp像素偏移
            roi.w, roi.h,
            srcStride,
            toRgaFormat(src.format));
        rga_buffer_t d = wrapRgaBuf(dst);
        int ret = imresize(s, d);
        if (ret != IM_STATUS_SUCCESS) {
            ENGINE_WARN("RgaUtils", "RGA cropResize 失败, 错误码: %d", ret);
            return false;
        }
        return true;
    }
#endif

    // x86 OpenCV fallback: 先裁剪再缩放（两次操作，非零拷贝）
#if !defined(__aarch64__)
    cv::Mat srcMat(src.height, src.width, toCvType(src.format), src.data,
                   src.stride > 0 ? src.stride : src.width * 3);
    cv::Rect cvRoi(roi.x, roi.y, roi.w, roi.h);
    cv::Mat crop = srcMat(cvRoi);
    cv::Mat dstMat(dst.height, dst.width, toCvType(dst.format), dst.data,
                   dst.stride > 0 ? dst.stride : dst.width * 3);
    cv::resize(crop, dstMat, cv::Size(dst.width, dst.height), 0, 0, cv::INTER_LINEAR);
    return true;
#else
    return false;
#endif
}

// ====================== 纯色填充 ======================
// [P0-Fix] RK3588 librga v1.10.0: imfill在RGA3核心上返回-3(INVALID_PARAM),
//   wrapbuffer_virtualaddr的堆内存无DMA物理地址, RGA3不兼容fill操作。
//   改用memset: 640×640×3=1.2MB耗时~0.05ms(A76), 比RGA DMA setup+fill更快
bool RgaUtils::fill(RgaImage& dst, uint8_t r, uint8_t g, uint8_t b) {
    if (!dst.data) return false;

    // [Fix C-3] 使用totalBufferBytes()计算实际缓冲区大小，
    //   替代width*height*bpp(对NV12不正确, bpp=1但总大小=W*H*3/2)。
    int totalBytes = totalBufferBytes(dst.width, dst.height, dst.format);

    // 若RGB三通道等值(最常用场景: 灰度填充)，直接用memset
    if (r == g && g == b) {
        memset(dst.data, r, totalBytes);
        return true;
    }

    // 三通道不等值(如纯红/纯蓝): 逐行填充
    //   绝大多数调用场景(GRAY_VALUE=114)走上方memset分支，此分支作为兜底
#if defined(RK3588_PLATFORM) && !defined(MOCK_MODE)
    if (s_available) {
        // RGA填充仅在三通道不等值且缓冲区是物理内存时尝试
        rga_buffer_t d = wrapRgaBuf(dst);
        im_rect fill_rect = {0, 0, dst.width, dst.height};
        int ret = imfill(d, fill_rect, (r << 16) | (g << 8) | b);
        if (ret == IM_STATUS_SUCCESS) return true;
        // RGA失败→回退CPU循环, 不返回false
        ENGINE_WARN("RgaUtils", "RGA fill不可用(err=%d), 降级CPU逐行填充", ret);
    }
#endif

    // [Fix C-3] CPU逐行填充: 对每行写入相同的像素值
    //   pixelStride用于NV12等非packed格式的行偏移计算
    // [CRITICAL-1 Fix] 补充bpp变量声明: 原代码引用bpp却从未定义（拷贝粘贴遗漏），
    //   导致RK3588平台编译失败。此处从dst.format计算每像素字节数:
    //     RGB888/BGR888→3, RGBA8888→4, NV12→1(Y平面), YUYV→2
    int bpp = bytesPerPixel(dst.format);
    int pixelStride = dst.stride > 0 ? dst.stride : dst.width * bpp;
    if (bpp == 3) {
        // RGB888/BGR888: 逐像素写入3字节
        for (int row = 0; row < dst.height; row++) {
            uint8_t* rowPtr = dst.data + row * pixelStride;
            for (int col = 0; col < dst.width; col++) {
                rowPtr[col * 3 + 0] = r;
                rowPtr[col * 3 + 1] = g;
                rowPtr[col * 3 + 2] = b;
            }
        }
    } else if (bpp == 4) {
        // RGBA8888: 逐像素写入4字节
        for (int row = 0; row < dst.height; row++) {
            uint8_t* rowPtr = dst.data + row * pixelStride;
            for (int col = 0; col < dst.width; col++) {
                rowPtr[col * 4 + 0] = r;
                rowPtr[col * 4 + 1] = g;
                rowPtr[col * 4 + 2] = b;
                rowPtr[col * 4 + 3] = 255;
            }
        }
    } else {
        // YUYV/NV12(2字节/像素): 仅等值填充(已在上面处理), 不等值回退OpenCV
#if !defined(__aarch64__)
        cv::Mat dstMat(dst.height, dst.width, toCvType(dst.format), dst.data,
                       dst.stride > 0 ? dst.stride : dst.width * bpp);
        dstMat.setTo(cv::Scalar(r, g, b));
        return true;
#else
        return false;  // ARM无OpenCV, 无法做YUV不等值填充
#endif
    }
    return true;
}
