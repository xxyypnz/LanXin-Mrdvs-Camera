import socket
import json
import struct
import threading
import cv2
import numpy as np
import requests  # 新增：用于和 Docker 通信

# 配置
SERVER_IP = "172.30.3.99"
SERVER_PORT = 5001
# Docker 服务的 URL (对应你 docker-compose 映射的端口)
DETECTOR_URL = "http://localhost:8000/detect" 

import socket
import json
import struct
import threading
import cv2
import numpy as np
import requests

# 配置
SERVER_IP = "172.30.3.99"
SERVER_PORT = 5001
DETECTOR_URL = "http://localhost:8000/detect"

def receiver_thread(sock):
    while True:
        try:
            # 1. 接收包头
            header = b''
            while len(header) < 28:
                chunk = sock.recv(28 - len(header))
                if not chunk: return
                header += chunk
            
            frame_id, time_len, s_ts, r_ts, payload_size = struct.unpack(">I I Q Q I", header)
            
            # 2. 接收图片
            img_data = b''
            while len(img_data) < payload_size:
                chunk = sock.recv(payload_size - len(img_data))
                if not chunk: return
                img_data += chunk

            # 3. 将二进制图发给 Docker 获取“结构化数据”
            detect_results = []
            try:
                # 这一步就是向后台柜台“问询”
                res = requests.post(DETECTOR_URL, files={'file': img_data}, timeout=1)
                detect_results = res.json().get("objects", [])
            except Exception as e:
                print(f"AI Service busy... {e}")

            # 4. 本地解码并在图上“画框”
            img = cv2.imdecode(np.frombuffer(img_data, np.uint8), cv2.IMREAD_COLOR)
            
            if img is not None:
                # 循环处理 Docker 返回的每一个物体信息
                for obj in detect_results:
                    x1, y1, x2, y2 = map(int, obj["bbox"])
                    label = obj["label"]
                    score = obj["score"]

                    # 在本地电脑上画框
                    cv2.rectangle(img, (x1, y1), (x2, y2), (0, 255, 0), 2)
                    # 在本地电脑上写字
                    text = f"{label} {score:.2f}"
                    cv2.putText(img, text, (x1, y1 - 10), 
                                cv2.FONT_HERSHEY_SIMPLEX, 0.5, (0, 255, 0), 2)

                cv2.imshow("Detection Result", img)
                if cv2.waitKey(1) & 0xFF == ord('q'): break
        except Exception as e:
            print(f"Error: {e}")
            break

def main():
    # 保持不变...
    client = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    try:
        client.connect((SERVER_IP, SERVER_PORT))
        print(f"[SUCCESS] Connected to {SERVER_IP}:{SERVER_PORT}")
    except Exception as e:
        print(f"[ERROR] Connection failed: {e}")
        return

    t = threading.Thread(target=receiver_thread, args=(client,), daemon=True)
    t.start()

    print("\n--- Command Menu ---")
    print("1: Send Resolution CMD (2006)")
    print("2: Send AutoExp CMD (2008)")
    print("3: Send Stream Start CMD (2002, chn:2, status:1)")
    print("q: Quit")

    while True:
        cmd = input("\nEnter choice: ")
        msg = None
        if cmd == '1':
            msg = {"cmdId": 2006, "dst": {"devId": 1, "chnId": 1}, "resolution": 1}
        elif cmd == '2':
            msg = {"cmdId": 2008, "dst": {"devId": 1, "chnId": 1}, "autoexplevel": 1}
        elif cmd == '3':
            msg = {"cmdId": 2002, "dst": {"devId": 1, "chnId": 2}, "status": 1}
        elif cmd == 'q':
            break
        
        if msg:
            json_str = json.dumps(msg)
            client.send(json_str.encode('utf-8'))
            print(f"[SENT] {json_str}")

    client.close()
    cv2.destroyAllWindows()

if __name__ == "__main__":
    main()