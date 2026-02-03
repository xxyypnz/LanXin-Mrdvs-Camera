import cv2
import numpy as np
from fastapi import FastAPI, File, UploadFile
import uvicorn
from detectron2.engine import DefaultPredictor
from detectron2.config import get_cfg
from detectron2 import model_zoo
from detectron2.data import MetadataCatalog

# 1. 初始化 FastAPI
app = FastAPI()

# 2. 初始化 Detectron2 (这部分代码只在启动时运行一次)
print("[INFO] 正在初始化 Detectron2 模型...")
cfg = get_cfg()
cfg.merge_from_file(model_zoo.get_config_file("COCO-InstanceSegmentation/mask_rcnn_R_50_FPN_3x.yaml"))

# 修改为下载模型到本地
# cfg.MODEL.WEIGHTS = model_zoo.get_checkpoint_url("COCO-InstanceSegmentation/mask_rcnn_R_50_FPN_3x.yaml")
cfg.MODEL.WEIGHTS = "/app/model_final_f10217.pkl" 
cfg.MODEL.ROI_HEADS.SCORE_THRESH_TEST = 0.5 
cfg.MODEL.DEVICE = "cuda" # 确保 GPU 可用

predictor = DefaultPredictor(cfg)
class_names = MetadataCatalog.get(cfg.DATASETS.TRAIN[0]).thing_classes
print("[INFO] 模型加载完毕，服务器已就绪。")

@app.post("/detect")
async def detect(file: UploadFile = File(...)):
    """
    这个函数会不断被调用。
    它接收图片，返回物体的位置和类别（结构化数据）。
    """
    # 读取图片字节
    img_bytes = await file.read()
    nparr = np.frombuffer(img_bytes, np.uint8)
    im = cv2.imdecode(nparr, cv2.IMREAD_COLOR)

    if im is None:
        return {"objects": []}

    # AI 推理
    outputs = predictor(im)
    instances = outputs["instances"].to("cpu")
    
    # 将检测到的结果打包成“结构化数据”
    detected_objects = []
    # 提取坐标 (bbox), 置信度 (scores), 类别 (classes)
    boxes = instances.pred_boxes.tensor.numpy()
    scores = instances.scores.numpy()
    classes = instances.pred_classes.numpy()

    for i in range(len(boxes)):
        detected_objects.append({
            "bbox": boxes[i].tolist(), # [x1, y1, x2, y2]
            "score": float(scores[i]),
            "label": class_names[classes[i]]
        })

    # 返回 JSON 给客户端
    return {"objects": detected_objects}

if __name__ == "__main__":
    # 启动服务器，让容器永远不会退出
    uvicorn.run(app, host="0.0.0.0", port=8000)