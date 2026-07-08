import os

# 你的训练图片文件夹路径（和你实际的结构一致）
image_dir = r"datasets\mydata\train\images"

# 输出的quant.txt文件路径
output_file = "quant.txt"

# 支持的图片后缀（自动识别）
extensions = ('.jpg', '.jpeg', '.png', '.bmp')

# 收集所有图片路径
image_paths = []
for root, dirs, files in os.walk(image_dir):
    for file in files:
        if file.lower().endswith(extensions):
            full_path = os.path.join(root, file)
            # 转换成相对路径（和你脚本里的格式一致）
            rel_path = os.path.relpath(full_path, os.getcwd())
            image_paths.append(rel_path)

# 写入quant.txt
with open(output_file, 'w', encoding='utf-8') as f:
    for path in image_paths[:200]:  # 取前200张，足够量化用了
        f.write(path + '\n')

print(f"✅ 已生成quant.txt，包含{len(image_paths[:200])}张图片路径")
print(f"文件位置：{os.path.abspath(output_file)}")