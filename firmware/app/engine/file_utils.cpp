#include "file_utils.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#pragma pack(push, 1)
// BMP文件头
typedef struct {
    uint16_t type;      // 文件标识，固定为0x4D42 ("BM")
    uint32_t size;      // 文件总字节数
    uint16_t reserved1; // 保留
    uint16_t reserved2; // 保留
    uint32_t off_bits;  // 像素数据偏移量
} bmp_file_header_t;

// BMP信息头
typedef struct {
    uint32_t size;          // 信息头大小
    int32_t  width;         // 图像宽度
    int32_t  height;        // 图像高度（正数表示倒序存储）
    uint16_t planes;        // 颜色平面数，固定为1
    uint16_t bit_count;     // 像素位数，24位真彩色
    uint32_t compression;   // 压缩方式，0表示不压缩
    uint32_t size_image;    // 像素数据大小
    int32_t  x_pels_per_meter;
    int32_t  y_pels_per_meter;
    uint32_t clr_used;
    uint32_t clr_important;
} bmp_info_header_t;
#pragma pack(pop)

int read_binary_file(const char *path, uint8_t **out_buf, int *out_size) {
    if (path == NULL || out_buf == NULL || out_size == NULL) return -1;

    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        printf("[File] open %s failed\n", path);
        return -1;
    }

    fseek(fp, 0, SEEK_END);
    int size = ftell(fp);
    fseek(fp, 0, SEEK_SET);

    uint8_t *buf = (uint8_t *)malloc(size);
    if (buf == NULL) {
        printf("[File] malloc failed, size: %d\n", size);
        fclose(fp);
        return -1;
    }

    // [FIX] 用 size_t 接收 fread 返回值再 (void) 标记，消除高版本 GCC -Wunused-result
    size_t nread = fread(buf, 1, size, fp);
    (void)nread;
    fclose(fp);

    *out_buf = buf;
    *out_size = size;
    return 0;
}

int read_bmp_image(const char *path, image_buffer_t *img) {
    if (path == NULL || img == NULL) return -1;

    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        printf("[File] open bmp file %s failed\n", path);
        return -1;
    }

    bmp_file_header_t file_hdr;
    bmp_info_header_t info_hdr;

    if (fread(&file_hdr, sizeof(file_hdr), 1, fp) != 1) {
        fclose(fp);
        return -1;
    }
    if (fread(&info_hdr, sizeof(info_hdr), 1, fp) != 1) {
        fclose(fp);
        return -1;
    }

    if (file_hdr.type != 0x4D42) {
        printf("[File] not a valid BMP file\n");
        fclose(fp);
        return -1;
    }
    if (info_hdr.bit_count != 24) {
        printf("[File] only support 24-bit BMP\n");
        fclose(fp);
        return -1;
    }
    if (info_hdr.compression != 0) {
        printf("[File] compressed BMP not supported\n");
        fclose(fp);
        return -1;
    }

    int width = info_hdr.width;
    int height = abs(info_hdr.height);
    int line_bytes = width * 3;
    int stride = (line_bytes + 3) & ~3; // 行对齐到4字节
    int img_size = width * height * 3;

    uint8_t *img_buf = (uint8_t *)malloc(img_size);
    if (img_buf == NULL) {
        printf("[File] malloc image buffer failed\n");
        fclose(fp);
        return -1;
    }

    // 跳转到像素数据起始位置
    fseek(fp, file_hdr.off_bits, SEEK_SET);

    uint8_t *line_buf = (uint8_t *)malloc(stride);
    if (line_buf == NULL) {
        free(img_buf);
        fclose(fp);
        return -1;
    }

    // BMP倒序存储，转换为正序RGB
    for (int i = 0; i < height; i++) {
        int y = info_hdr.height > 0 ? (height - 1 - i) : i;
        // [FIX] 用 size_t 接收 fread 返回值再 (void) 标记，消除高版本 GCC -Wunused-result
        size_t nread = fread(line_buf, 1, stride, fp);
        (void)nread;
        for (int x = 0; x < width; x++) {
            img_buf[y * line_bytes + x * 3 + 0] = line_buf[x * 3 + 2]; // R
            img_buf[y * line_bytes + x * 3 + 1] = line_buf[x * 3 + 1]; // G
            img_buf[y * line_bytes + x * 3 + 2] = line_buf[x * 3 + 0]; // B
        }
    }

    free(line_buf);
    fclose(fp);

    img->virt_addr = img_buf;
    img->width = width;
    img->height = height;
    img->format = IMAGE_FORMAT_RGB_888;
    img->size = img_size;
    img->fd = -1;
    return 0;
}

int save_bmp_image(const char *path, image_buffer_t *img) {
    if (path == NULL || img == NULL || img->virt_addr == NULL) return -1;
    if (img->format != IMAGE_FORMAT_RGB_888) {
        printf("[File] only support RGB888 format for saving BMP\n");
        return -1;
    }

    FILE *fp = fopen(path, "wb");
    if (fp == NULL) {
        printf("[File] create bmp file %s failed\n", path);
        return -1;
    }

    int width = img->width;
    int height = img->height;
    int line_bytes = width * 3;
    int stride = (line_bytes + 3) & ~3;
    int padding = stride - line_bytes;
    int img_data_size = stride * height;

    bmp_file_header_t file_hdr;
    bmp_info_header_t info_hdr;
    memset(&file_hdr, 0, sizeof(file_hdr));
    memset(&info_hdr, 0, sizeof(info_hdr));

    file_hdr.type = 0x4D42;
    file_hdr.size = sizeof(file_hdr) + sizeof(info_hdr) + img_data_size;
    file_hdr.off_bits = sizeof(file_hdr) + sizeof(info_hdr);

    info_hdr.size = sizeof(info_hdr);
    info_hdr.width = width;
    info_hdr.height = height; // 正数表示倒序
    info_hdr.planes = 1;
    info_hdr.bit_count = 24;
    info_hdr.compression = 0;
    info_hdr.size_image = img_data_size;
    info_hdr.x_pels_per_meter = 2835;
    info_hdr.y_pels_per_meter = 2835;

    fwrite(&file_hdr, sizeof(file_hdr), 1, fp);
    fwrite(&info_hdr, sizeof(info_hdr), 1, fp);

    uint8_t pad_buf[3] = {0};
    // 倒序写入
    for (int i = height - 1; i >= 0; i--) {
        const uint8_t *src_line = img->virt_addr + i * line_bytes;
        for (int x = 0; x < width; x++) {
            uint8_t bgr[3];
            bgr[0] = src_line[x * 3 + 2]; // B
            bgr[1] = src_line[x * 3 + 1]; // G
            bgr[2] = src_line[x * 3 + 0]; // R
            fwrite(bgr, 1, 3, fp);
        }
        if (padding > 0) {
            fwrite(pad_buf, 1, padding, fp);
        }
    }

    fclose(fp);
    return 0;
}