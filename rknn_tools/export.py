from ultralytics import YOLO

# 加载你训练好的 best.pt
model = YOLO("runs/detect/nut_defect/exp_final-2/weights/best.pt")

# 导出 ONNX（文档要求：imgsz=640）
model.export(format="onnx", imgsz=640, opset=12, simplify=True)