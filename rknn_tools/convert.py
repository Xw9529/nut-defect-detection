# convert.py （直接复制运行）
from rknn.api import RKNN

rknn = RKNN(verbose=True)
# 1. 加载你的螺母缺陷ONNX模型
rknn.load_onnx(model="./best.onnx")
# 2. 配置RK3588参数
rknn.config(
    target_platform="rk3588",
    quantized_dtype="asymmetric_quantized-u8",  # 量化提升速度
    mean_values=[[0, 0, 0]],
    std_values=[[255, 255, 255]],  # 和你Python里的归一化一致
    output_optimize=True
)
# 3. 转换模型
rknn.build(do_quantization=False)  # 先跑浮点版，没问题再量化
rknn.export_rknn("./nut_defect.rknn")
rknn.release()
print("✅ 模型转换完成，生成 nut_defect.rknn")