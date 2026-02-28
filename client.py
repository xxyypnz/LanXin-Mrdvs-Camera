import json
import struct
import threading
import cv2
import numpy as np
import websocket  # pip install websocket-client

# 配置
SERVER_IP = "172.30.3.99"
SERVER_PORT = 5001
WS_URL = f"ws://{SERVER_IP}:{SERVER_PORT}"

class WSClient:
    def __init__(self):
        self.ws = None
        self.running = True
        # 存储最新的避障信息，供 RGB 渲染时使用
        self.last_obstacle_data = None 

    def on_message(self, ws, message):
        # --- 分流处理 1: 处理二进制帧 (RGB 图像) ---
        if isinstance(message, bytes):
            self._handle_rgb_frame(message)
        
        # --- 分流处理 2: 处理字符串消息 (障碍物/AI JSON) ---
        elif isinstance(message, str):
            self._handle_json_data(message)

    def _handle_rgb_frame(self, message):
        try:
            if len(message) < 28: return
            header = message[:28]
            frame_id, _, _, _, payload_size = struct.unpack(">I I Q Q I", header)
            img_data = message[28:28+payload_size]
            
            img = cv2.imdecode(np.frombuffer(img_data, np.uint8), cv2.IMREAD_COLOR)
            
            if img is not None:
                # 【融合优势】：如果此时有避障数据，直接画在图上
                self._draw_overlay(img)
                
                cv2.imshow("Integrated Monitor", img)
                if cv2.waitKey(1) & 0xFF == ord('q'):
                    self.running = False
        except Exception as e:
            print(f"RGB Decode Error: {e}")

    def _handle_json_data(self, message):
        try:
            data = json.loads(message)
            # 区分消息类型
            if data.get("type") == "OBSTACLE_REPORT":
                self.last_obstacle_data = data
                # 打印到控制台作为调试
                print(f"[OBSTACLE] Level: {data['alert_level']}, MinDist: {data['nearest_dist']}mm")
        except Exception as e:
            print(f"JSON Parse Error: {e}")

    def _draw_overlay(self, img):
        """ 在 RGB 帧上叠加避障信息 """
        if self.last_obstacle_data:
            level = self.last_obstacle_data.get("alert_level", "SAFE")
            dist = self.last_obstacle_data.get("nearest_dist", 0)
            
            # 设置颜色：危险则红色，警告则黄色，安全则绿色
            color = (0, 255, 0)
            if level == "CRITICAL": color = (0, 0, 255)
            elif level == "WARNING": color = (0, 255, 255)

            # 在左上角绘制文字
            cv2.putText(img, f"STATUS: {level}", (20, 40), 
                        cv2.FONT_HERSHEY_SIMPLEX, 0.8, color, 2)
            cv2.putText(img, f"DIST: {dist:.0f}mm", (20, 80), 
                        cv2.FONT_HERSHEY_SIMPLEX, 0.8, color, 2)
            
    def on_error(self, ws, error):
        print(f"[ERROR] {error}")

    def on_close(self, ws, close_status_code, close_msg):
        print(f"[CLOSED] Connection closed: {close_status_code} - {close_msg}")

    def on_open(self, ws):
        print(f"[SUCCESS] Connected to {WS_URL}")

    def run_ws(self):
        self.ws = websocket.WebSocketApp(
            WS_URL,
            on_open=self.on_open,
            on_message=self.on_message,
            on_error=self.on_error,
            on_close=self.on_close
        )
        self.ws.run_forever()

def main():
    client = WSClient()
    
    # 在后台线程运行 WebSocket 事件循环
    ws_thread = threading.Thread(target=client.run_ws, daemon=True)
    ws_thread.start()

    print("\n[READY] 请输入原始 JSON 字符串 (如: {\"cmdId\": 2002, \"statusId\": 1})")
    print("输入 'q' 退出")

    while client.running:
        try:
            raw_str = input("\nEnter json_str: ")
            
            if raw_str.lower() == 'q':
                break

            if raw_str and client.ws and client.ws.sock and client.ws.sock.connected:
                try:
                    # 验证 JSON
                    json.loads(raw_str) 
                    # WebSocket 发送文本
                    client.ws.send(raw_str)
                    print(f"[SENT OK] {raw_str}")
                except json.JSONDecodeError as e:
                    print(f"[ERROR] 非法 JSON 格式: {e}")
            else:
                print("[ERROR] WebSocket 未连接")
        except KeyboardInterrupt:
            break

    if client.ws:
        client.ws.close()
    cv2.destroyAllWindows()

if __name__ == "__main__":
    main()