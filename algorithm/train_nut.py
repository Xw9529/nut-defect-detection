from ultralytics import YOLO

# 直接加载预训练模型，从头开始训练（你已经下载过yolov8n.pt，不会再重新下载）
model = YOLO("yolov8n.pt")

# 适配CPU训练的配置，和你之前的设置完全一致
model.train(
    data="mydata.yaml",  # 指向你的配置文件（不用改，和你现在的路径匹配）
    epochs=150,          # 训练轮次
    imgsz=640,           # 图片尺寸
    batch=4,             # CPU训练用的batch大小，避免内存不足
    device='cpu',        # 用CPU训练，不用改
    workers=2,
    patience=20,         # 早停防止过拟合
    project="nut_defect",
    name="exp_final",
    augment=True,
    mixup=0.1
)