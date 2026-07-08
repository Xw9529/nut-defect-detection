#ifndef FILE_UTILS_H
#define FILE_UTILS_H

#include "image_utils.h"

/**
 * @brief 读取24位真彩色BMP图片
 * @param path 图片路径
 * @param img 输出RGB888格式图像（内存由函数分配，需调用者释放）
 * @return 0成功，负数失败
 */
int read_bmp_image(const char *path, image_buffer_t *img);

/**
 * @brief 保存24位真彩色BMP图片
 * @param path 保存路径
 * @param img 输入RGB888格式图像
 * @return 0成功，负数失败
 */
int save_bmp_image(const char *path, image_buffer_t *img);

/**
 * @brief 读取二进制文件到内存
 * @param path 文件路径
 * @param out_buf 输出缓冲区指针（需调用者free）
 * @param out_size 输出文件大小
 * @return 0成功，负数失败
 */
int read_binary_file(const char *path, uint8_t **out_buf, int *out_size);

#endif // FILE_UTILS_H