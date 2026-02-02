import socket
import json
import struct
import threading
import cv2
import numpy as np

# 配置
SERVER_IP = "172.30.3.99"
SERVER_PORT = 5001

def receiver_thread(sock):
    """ 处理二进制帧数据的接收和解码 """
    while True:
        try:
            # 1. 读取包头 (28字节)
            header_data = b''
            while len(header_data) < 28:
                chunk = sock.recv(28 - len(header_data))
                if not chunk: return
                header_data += chunk
            
            # 2. 解析包头 (大端序)
            # [0-3]ID, [4-7]TimeLen, [8-15]ST, [16-23]RT, [24-27]PayloadSize
            frame_id, time_len, s_ts, r_ts, payload_size = struct.unpack(">I I Q Q I", header_data)
            
            # 3. 读取 JPEG 负载
            img_data = b''
            while len(img_data) < payload_size:
                chunk = sock.recv(payload_size - len(img_data))
                if not chunk: return
                img_data += chunk
            
            # 4. 解码并显示
            nparr = np.frombuffer(img_data, np.uint8)
            img = cv2.imdecode(nparr, cv2.IMREAD_COLOR)
            
            if img is not None:
                cv2.putText(img, f"ID:{frame_id} TS:{s_ts}", (10, 30), 
                            cv2.FONT_HERSHEY_SIMPLEX, 1, (0, 255, 0), 2)
                cv2.imshow("Stream", img)
                if cv2.waitKey(1) & 0xFF == ord('q'):
                    break
        except Exception as e:
            print(f"Receiver error: {e}")
            break

def main():
    client = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    try:
        client.connect((SERVER_IP, SERVER_PORT))
        print(f"[SUCCESS] Connected to {SERVER_IP}:{SERVER_PORT}")
    except Exception as e:
        print(f"[ERROR] Connection failed: {e}")
        return

    # 启动接收线程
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
            # 注意：此处 chnId 必须为 2 才能匹配你 C++ 中的过滤条件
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