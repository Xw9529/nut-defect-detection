#include "image_utils.h"
#include <string.h>
#include <stdio.h>
#include <math.h>

// [FIX] 用 RK3588_PLATFORM && !MOCK_MODE 双重宏包裹全部 RGA 核心逻辑，
//       非 RK3588 平台提供返回错误码的空实现，保证编译零报错。
#if defined(RK3588_PLATFORM) && !defined(MOCK_MODE)

// 自定义格式转RGA格式
static inline RgaSURF_FORMAT get_rga_format(image_format_t fmt) {
    switch (fmt) {
        case IMAGE_FORMAT_RGB_888:   return RK_FORMAT_RGB_888;
        case IMAGE_FORMAT_BGR_888:   return RK_FORMAT_BGR_888;
        case IMAGE_FORMAT_NV12:      return RK_FORMAT_YCbCr_420_SP;
        case IMAGE_FORMAT_NV21:      return RK_FORMAT_YCrCb_420_SP;
        case IMAGE_FORMAT_BGRA_8888: return RK_FORMAT_BGRA_8888;
        case IMAGE_FORMAT_RGBA_8888: return RK_FORMAT_RGBA_8888;
        default: return RK_FORMAT_UNKNOWN;
    }
}

// 计算图像字节数
static inline int get_image_size(int width, int height, image_format_t fmt) {
    // YUV420SP要求宽高为偶数
    if ((fmt == IMAGE_FORMAT_NV12 || fmt == IMAGE_FORMAT_NV21) &&
        (width % 2 != 0 || height % 2 != 0)) {
        printf("[ImageUtils] YUV420SP格式要求宽高为偶数\n");
        return 0;
    }

    switch (fmt) {
        case IMAGE_FORMAT_RGB_888:
        case IMAGE_FORMAT_BGR_888:
            return width * height * 3;
        case IMAGE_FORMAT_NV12:
        case IMAGE_FORMAT_NV21:
            return width * height * 3 / 2;
        case IMAGE_FORMAT_BGRA_8888:
        case IMAGE_FORMAT_RGBA_8888:
            return width * height * 4;
        default:
            return 0;
    }
}

// 智能包装RGA缓冲区（优先使用DMA fd，提高性能）
static rga_buffer_t wrap_image_buffer(image_buffer_t* img) {
    if (img->fd >= 0) {
        return wrapbuffer_fd(img->fd, img->width, img->height, get_rga_format(img->format));
    } else {
        return wrapbuffer_virtualaddr(img->virt_addr, img->width, img->height, get_rga_format(img->format));
    }
}

int rga_resize(image_buffer_t* src, image_buffer_t* dst, float scale) {
    if (!src || !dst || !src->virt_addr || !dst->virt_addr || scale <= 0.0f) {
        printf("[RGA] 无效的缩放参数\n");
        return -1;
    }

    rga_buffer_t src_buf = wrap_image_buffer(src);
    rga_buffer_t dst_buf = wrap_image_buffer(dst);

    int ret = imresize(src_buf, dst_buf, scale);
    if (ret != IM_STATUS_SUCCESS) {
        printf("[RGA] 缩放失败，错误码：%d\n", ret);
        return -1;
    }

    return 0;
}

int rga_format_convert(image_buffer_t* src, image_buffer_t* dst) {
    if (!src || !dst || !src->virt_addr || !dst->virt_addr) {
        printf("[RGA] 无效的格式转换参数\n");
        return -1;
    }

    if (src->width != dst->width || src->height != dst->height) {
        printf("[RGA] 格式转换要求源图和目标图宽高一致\n");
        return -1;
    }

    rga_buffer_t src_buf = wrap_image_buffer(src);
    rga_buffer_t dst_buf = wrap_image_buffer(dst);

    int ret = imcvtcolor(src_buf, dst_buf, get_rga_format(src->format), get_rga_format(dst->format));
    if (ret != IM_STATUS_SUCCESS) {
        printf("[RGA] 格式转换失败，错误码：%d\n", ret);
        return -1;
    }

    return 0;
}

// [FIX] 新版 rga_buffer_t 已移除 offset / uv_offset / uv_addr 成员，
//       改用 vir_addr 指针偏移实现 ROI 起始位置定位，业务语义完全等价。
static void setup_roi_buffer(rga_buffer_t* buf, image_buffer_t* dst,
                              int roi_w, int roi_h, int pad_x, int pad_y) {
    memset(buf, 0, sizeof(rga_buffer_t));
    buf->width = roi_w;
    buf->height = roi_h;
    buf->format = get_rga_format(dst->format);
    buf->fd = dst->fd;

    if (buf->format == RK_FORMAT_YCbCr_420_SP || buf->format == RK_FORMAT_YCrCb_420_SP) {
        // YUV420SP: vir_addr 指向 Y 平面 ROI 起始像素
        // UV 平面由 RGA 驱动按 Y 起始地址 + width*height 自动定位
        int y_offset = pad_y * dst->width + pad_x;
        buf->vir_addr = dst->virt_addr + y_offset;
    } else {
        // RGB/BGRA: vir_addr 指向 ROI 起始像素
        int bpp = get_image_size(1, 1, dst->format);
        int offset = pad_y * dst->width * bpp + pad_x * bpp;
        buf->vir_addr = dst->virt_addr + offset;
    }
}

int letterbox_preprocess(image_buffer_t* src, image_buffer_t* dst,
                         int target_w, int target_h, uint8_t pad_value,
                         float* scale_out, int* pad_x_out, int* pad_y_out) {
    if (!src || !dst || !dst->virt_addr || target_w <= 0 || target_h <= 0) {
        printf("[Preprocess] 无效的Letterbox参数\n");
        return -1;
    }

    // 计算等比缩放参数
    float scale = fminf((float)target_w / src->width, (float)target_h / src->height);
    int scaled_w = (int)(src->width * scale);
    int scaled_h = (int)(src->height * scale);
    int pad_x = (target_w - scaled_w) / 2;
    int pad_y = (target_h - scaled_h) / 2;

    // 返回参数
    if (scale_out) *scale_out = scale;
    if (pad_x_out) *pad_x_out = pad_x;
    if (pad_y_out) *pad_y_out = pad_y;

    // 先填充整个目标区域为指定灰度值
    memset(dst->virt_addr, pad_value, dst->size);

    // 构造RGA目标缓冲区
    rga_buffer_t src_buf = wrap_image_buffer(src);
    rga_buffer_t dst_buf;
    setup_roi_buffer(&dst_buf, dst, scaled_w, scaled_h, pad_x, pad_y);

    // RGA硬件缩放
    int ret = imresize(src_buf, dst_buf, scale);
    if (ret != IM_STATUS_SUCCESS) {
        printf("[Preprocess] Letterbox缩放失败，错误码：%d\n", ret);
        return -1;
    }

    return 0;
}

int letterbox_preprocess_from_rga(rga_buffer_handle_t src_hdl, int src_w, int src_h,
                                  image_buffer_t* dst, int target_w, int target_h,
                                  uint8_t pad_value, float* scale_out,
                                  int* pad_x_out, int* pad_y_out) {
    if (!src_hdl || !dst || !dst->virt_addr || target_w <= 0 || target_h <= 0) {
        printf("[Preprocess] 无效的RGA Letterbox参数\n");
        return -1;
    }

    // 计算等比缩放参数
    float scale = fminf((float)target_w / src_w, (float)target_h / src_h);
    int scaled_w = (int)(src_w * scale);
    int scaled_h = (int)(src_h * scale);
    int pad_x = (target_w - scaled_w) / 2;
    int pad_y = (target_h - scaled_h) / 2;

    // 返回参数
    if (scale_out) *scale_out = scale;
    if (pad_x_out) *pad_x_out = pad_x;
    if (pad_y_out) *pad_y_out = pad_y;

    // 先填充整个目标区域为指定灰度值
    memset(dst->virt_addr, pad_value, dst->size);

    // 包装源缓冲区（默认NV12格式，相机输出）
    rga_buffer_t src_buf = wrapbuffer_handle(src_hdl, src_w, src_h, RK_FORMAT_YCbCr_420_SP);

    // 构造RGA目标缓冲区
    rga_buffer_t dst_buf;
    setup_roi_buffer(&dst_buf, dst, scaled_w, scaled_h, pad_x, pad_y);

    // RGA硬件缩放 + 格式转换
    int ret = imresize(src_buf, dst_buf, scale);
    if (ret != IM_STATUS_SUCCESS) {
        printf("[Preprocess] RGA缩放失败，错误码：%d\n", ret);
        return -1;
    }

    return 0;
}

#else  // !defined(RK3588_PLATFORM) || defined(MOCK_MODE)
// ====== 非 RK3588 平台：空实现，返回错误码，保证编译通过 ======
int rga_resize(image_buffer_t*, image_buffer_t*, float) {
    printf("[RGA] 非RK3588平台，rga_resize 不可用\n");
    return -1;
}
int rga_format_convert(image_buffer_t*, image_buffer_t*) {
    printf("[RGA] 非RK3588平台，rga_format_convert 不可用\n");
    return -1;
}
int letterbox_preprocess(image_buffer_t*, image_buffer_t*,
                         int, int, uint8_t, float*, int*, int*) {
    printf("[Preprocess] 非RK3588平台，letterbox_preprocess 不可用\n");
    return -1;
}
int letterbox_preprocess_from_rga(rga_buffer_handle_t, int, int,
                                  image_buffer_t*, int, int, uint8_t,
                                  float*, int*, int*) {
    printf("[Preprocess] 非RK3588平台，letterbox_preprocess_from_rga 不可用\n");
    return -1;
}
#endif // RK3588_PLATFORM && !MOCK_MODE