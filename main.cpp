#include <string>
#include <thread>
#include <cstdint>
#include <utility>
#include <iostream>
#include <atomic>
#include <set>
#include <cmath>

#include <stdio.h>
#include <stdlib.h>    
#include <string.h>    
#include <unistd.h>    
#include <sys/types.h> 
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h> 
#include <pthread.h>   
#include <sys/epoll.h> 
#include <errno.h>
#include <fcntl.h>  

#include <json.hpp>
#include <jpeglib.h>
#include <png.h>
#include <opencv2/opencv.hpp>
#include <hv/WebSocketServer.h>

#include "lx_camera_api.h"
#include "lx_camera_application.h"
#include "lx_camera_define.h"

#include "common.h"

/*
使用条件变量代替sleep
使用智能指针防止崩溃跳过onclose中的delete
处理rgb的复用性
*/

#define PORT 5001

using json = nlohmann::json;

DcHandle g_handle = -1;
std::atomic<bool> g_running{true};

hv::WebSocketServer g_ws_server;
std::set<WebSocketChannelPtr> g_ws_clients;
std::mutex g_ws_mutex; // 保护 g_ws_clients 的锁

SafeBox<FrameWrapper> g_rgb_data;
SafeBox<FrameWrapper> g_ai_data;
SafeBox<FrameWrapper> g_obstacle_data;

/* 功能函数区域*/

std::vector<unsigned char> encode_jpeg_memory(FrameDataInfo* frame) {
    if (!frame || !frame->frame_data) return {};

    // --- 预处理：16位转8位 ---
    std::vector<uint8_t> tmp_buf8;
    void* actual_data = frame->frame_data;
    int components = 3;

    // --- libjpeg 标准配置 ---
    struct jpeg_compress_struct cinfo;
    struct jpeg_error_mgr jerr;
    cinfo.err = jpeg_std_error(&jerr);
    jpeg_create_compress(&cinfo);

    unsigned long jpeg_length = 0;
    unsigned char *jpeg_output = nullptr;
    jpeg_mem_dest(&cinfo, &jpeg_output, &jpeg_length);

    cinfo.image_width = frame->frame_width;
    cinfo.image_height = frame->frame_height;
    cinfo.input_components = components;
    cinfo.in_color_space = (components == 3) ? JCS_RGB : JCS_GRAYSCALE;

    jpeg_set_defaults(&cinfo);
    jpeg_set_quality(&cinfo, 80, TRUE);
    jpeg_start_compress(&cinfo, TRUE);

    // 关键：stride 现在基于 8 位数据计算
    int row_stride = frame->frame_width * components;
    JSAMPROW row_pointer[1];
    uint8_t* raw_ptr = (uint8_t*)actual_data;

    while (cinfo.next_scanline < cinfo.image_height) {
        row_pointer[0] = &raw_ptr[cinfo.next_scanline * row_stride];
        jpeg_write_scanlines(&cinfo, row_pointer, 1);
    }

    jpeg_finish_compress(&cinfo);
    jpeg_destroy_compress(&cinfo);

    std::vector<unsigned char> result;
    if (jpeg_output) {
        result.assign(jpeg_output, jpeg_output + jpeg_length);
        free(jpeg_output);
    }
    return result;
}

/**
 * 协议结构说明：
 * [0-3]   Frame ID (4 byte)
 * [4-7]   Time segment length (4 byte, 固定为16)
 * [8-15]  Sensor Timestamp (8 byte)
 * [16-23] Receive Timestamp (8 byte)
 * [24-27] Payload Size (4 byte, JPEG数据长度)
 * [28-...] JPEG Data
 */
std::vector<unsigned char> frame_pack(FrameDataInfo *frame, int frame_id) {
    // 1. 调用编码逻辑
    std::vector<unsigned char> jpeg_data = encode_jpeg_memory(frame);
    if (jpeg_data.empty()){
        printf("error in func: %s\n", __func__);
        return {};
    }

    // 2. 计算总长度：包头 (28字节) + 数据
    size_t header_size = 28;
    size_t total_size = header_size + jpeg_data.size();
    
    std::vector<unsigned char> send_data;
    send_data.reserve(total_size);

    // 辅助闭包：压入大端序 32位 整数
    auto push_u32_be = [&](uint32_t val) {
        for(int i = 3; i >= 0; i--){
            send_data.push_back((unsigned char)((val >> (i * 8)) & 0xFF));
        }
    };

    // 辅助闭包：压入大端序 64位 整数
    auto push_u64_be = [&](uint64_t val) {
        for (int i = 7; i >= 0; --i) {
            send_data.push_back((unsigned char)((val >> (i * 8)) & 0xFF));
        }
    };

    // 3. 构造包头
    push_u32_be((uint32_t)frame_id);            // Frame ID
    push_u32_be(16);                            // Time length (8字节+8字节=16)
    push_u64_be(frame->sensor_timestamp);       // 传感器时间戳
    push_u64_be(frame->recv_timestamp);         // 接收时间戳
    push_u32_be((uint32_t)jpeg_data.size());    // JPEG图片长度
    
    // 4. 追加 JPEG 数据
    send_data.insert(send_data.end(), jpeg_data.begin(), jpeg_data.end());

    return send_data;
}

/* 功能函数处理区域结束*/

void CallbackFunc(FrameInfo *frame, void *usr_data){
    if(frame->frame_state != LX_SUCCESS || frame == nullptr){
        printf("%s error\n", __func__);
        return;
    }

    if(frame->rgb_data.frame_data){
        FrameWrapper ai_wrapper, rgb_wrapper;
        ai_wrapper.deepCopyFrom(&frame->rgb_data);
        rgb_wrapper.deepCopyFrom(&frame->rgb_data);
        g_ai_data.set(ai_wrapper);
        g_rgb_data.set(rgb_wrapper);
    }

    if(frame->app_data.frame_data){
        FrameWrapper obstacle_wrapper;
        obstacle_wrapper.deepCopyFrom(&frame->app_data);
        g_obstacle_data.set(obstacle_wrapper);
    }
}

void ws_threadFunc(){
    printf("启动线程: WebSocket Server\n");

    hv::WebSocketService ws;
    ws.onopen = [](const WebSocketChannelPtr& channel, const HttpRequestPtr& req){
        ClientContext *ctx = new ClientContext();
        ctx->cmdId = INIT;
        ctx->statusId = EXIT;
        channel->setContext(ctx);
        
        {
            std::lock_guard<std::mutex> lock(g_ws_mutex);
            g_ws_clients.insert(channel);
            printf("[WebSocket] Client connected: %s\n", channel->peeraddr().c_str());
        }
    };

    ws.onclose = [](const WebSocketChannelPtr& channel){
        ClientContext *ctx = (ClientContext*)channel->ctx_;
        if(ctx){
            delete ctx;
            channel->setContext(nullptr);
        }

        {
            std::lock_guard<std::mutex> lock(g_ws_mutex);
            g_ws_clients.erase(channel);
            printf("[WebSocket] Client disconnected: %s\n", channel->peeraddr().c_str());
        }
    };

    ws.onmessage = [](const WebSocketChannelPtr& channel, const std::string& msg){ 
        printf("[WebSocket] Received message from %s: %s\n", channel->peeraddr().c_str(), msg.c_str());
        try{
            json j = json::parse(msg);
            int cmdId = j.at("cmdId").get<int>();
            int statusId = j.at("statusId").get<int>();
            ClientContext *ctx = (ClientContext*)channel->ctx_;
            if(ctx){
                std::lock_guard<std::mutex> lock(g_ws_mutex);
                ctx->cmdId = cmdId;
                ctx->statusId = statusId;
                // channel->setContext(ctx); 
                // 局部构造的ctx和channel->ctx_指向同一片内存, 无需更新上下文
                printf("[WebSocket] Updated context for %s: cmdId=%d, statusId=%d\n", channel->peeraddr().c_str(), cmdId, statusId);
            }
        }catch(const json::exception& e){
            fprintf(stderr, "[WebSocket] JSON parse error: %s | Data: %s\n", e.what(), msg.c_str());
        }
    };

    g_ws_server.registerWebSocketService(&ws);
    g_ws_server.setPort(PORT);
    g_ws_server.run(); // 阻塞运行，直到 stop() 被调用

printf("WebSocket Server stopped.\n");
}

#if 1
// 直接发送JPEG数据的线程
void rgb_threadFunc(){
    printf("启动线程: RGB Stream Sender\n");

    FrameWrapper local_rgb_wrapper;
    int frame_id = 0;
    uint64_t last_timestamp = 0;

    while(g_running){
        std::vector<WebSocketChannelPtr> targets;
        {
            std::lock_guard<std::mutex> lock(g_ws_mutex);
            for(auto const& channel : g_ws_clients){
                // std::lock_guard<std::mutex> ctx_lock(channel->mutex_);
                // 不需要再加锁
                ClientContext *ctx = (ClientContext*)channel->ctx_;
                if(ctx && ctx->cmdId == RGB && ctx->statusId == START){
                    targets.push_back(channel);
                }
            }
        }

        if(targets.empty()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }
        
        if(!g_rgb_data.hasData()){
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }
        g_rgb_data.copyTo(local_rgb_wrapper);

        if(local_rgb_wrapper.info.sensor_timestamp == last_timestamp) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }
        last_timestamp = local_rgb_wrapper.info.sensor_timestamp;

        if(local_rgb_wrapper.info.frame_data == nullptr) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }

        frame_id++;
        std::vector<unsigned char> pack = frame_pack(&local_rgb_wrapper.info, frame_id);
        if(pack.empty()) continue;
        for(auto const& channel : targets){
            if(!channel->isConnected()) continue;
            int sent = channel->send((const char*)pack.data(), pack.size());
            if(sent < 0){
                fprintf(stderr, "[WebSocket] Failed to send data to %s: %s\n", channel->peeraddr().c_str(), strerror(errno));
            }
        }
        // 关键检查：强制限制最高帧率（例如约 30fps）
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
    }
}
#endif

// 自定义rknn的ai处理线程
void ai_threadFunc(){

}

void obstacle_threadFunc() {
    printf("[OBSTACLE] 启动避障数据处理线程\n");

    int frame_id = 0;

    while (g_running) {
        // ==========================================
        // 第一步：主动阻塞获取最新帧
        // ==========================================
        auto ret = DcSetCmd(g_handle, LX_CMD_GET_NEW_FRAME);
        if (ret != LX_SUCCESS && ret != LX_E_FRAME_ID_NOT_MATCH && ret != LX_E_FRAME_MULTI_MACHINE) {
            if (ret == LX_E_RECONNECTING) {
                printf("[OBSTACLE] 设备重连中...\n");
                std::this_thread::sleep_for(std::chrono::seconds(1));
            }
            continue; // 获取失败，重试
        }

        // 走到这里，说明 SDK 内部缓冲区已经更新完毕！
        frame_id++;
// if(frame_id % 30 == 0) printf("[OBSTACLE] 获取新帧: %d\n", frame_id);
        // ==========================================
        // 第二步：处理避障数据 (直接解析，无需深拷贝)
        // ==========================================
        void* alg_ptr = nullptr;
        if (DcGetPtrValue(g_handle, LX_PTR_ALGORITHM_OUTPUT, &alg_ptr) == LX_SUCCESS && alg_ptr != nullptr) {
            // 注意：V2 算法对应的是 LxAvoidanceOutputN 结构体
            LxAvoidanceOutputN* obs_data = (LxAvoidanceOutputN*)alg_ptr;
if(frame_id % 20 == 0){
    printf("[OBSTACLE] 避障数据: state=%d, groundPlane=[%f, %f, %f], number_3d=%u, number_box=%u\n", obs_data->state, obs_data->groundPlane.a, obs_data->groundPlane.b, obs_data->groundPlane.c, obs_data->number_3d, obs_data->number_box);
}

            // 检查 WebSocket 订阅
            std::vector<WebSocketChannelPtr> obs_targets;
            {
                std::lock_guard<std::mutex> lock(g_ws_mutex);
                for (auto const& channel : g_ws_clients) {
                    ClientContext *ctx = (ClientContext*)channel->ctx_;
                    if (ctx && ctx->cmdId == OBSTACLE && ctx->statusId == START) {
                        obs_targets.push_back(channel);
                    }
                }
            }

            if (!obs_targets.empty() && obs_data->number_box > 0) {
                json j_list = json::array();
                float min_dist = 9999.0f;
                std::string alert_level = "SAFE";

                // 直接遍历 SDK 原始指针，非常安全！
                for (uint32_t i = 0; i < obs_data->number_box; ++i) {
                    LxObstacleBoxN& box = obs_data->obstacleBoxs[i];
                    float x = box.center[0];
                    float y = box.center[1];
                    float z = box.center[2]; // 距离
                    float dist = std::sqrt(x*x + y*y + z*z);

                    if (dist < min_dist) min_dist = dist;

                    json j_box;
                    j_box["id"] = i;
                    j_box["pos"] = { {"x", x}, {"y", y}, {"z", z} };
                    j_box["size"] = { {"w", box.width}, {"h", box.height}, {"d", box.depth} };
                    j_box["dist"] = dist;
                    j_list.push_back(j_box);
                }

                if (min_dist < 500.0f) alert_level = "CRITICAL";
                else if (min_dist < 1500.0f) alert_level = "WARNING";

                json j_final;
                j_final["type"] = "OBSTACLE_REPORT";
                j_final["alert_level"] = alert_level;
                j_final["nearest_dist"] = min_dist;
                j_final["obstacles"] = j_list;

                std::string send_msg = j_final.dump();
                for (auto const& channel : obs_targets) {
                    if (channel->isConnected()) channel->send(send_msg);
                }
            }
        }

#if 0
        // ==========================================
        // 第三步：处理 RGB 图像数据 (按需拉取)
        // ==========================================
        void* frame_ptr = nullptr;
        // 注意：获取 LX_PTR_FRAME_DATA 相当于获取之前回调里的 FrameInfo*
        if (DcGetPtrValue(g_handle, LX_PTR_FRAME_DATA, &frame_ptr) == LX_SUCCESS && frame_ptr != nullptr) {
            FrameInfo* frame = (FrameInfo*)frame_ptr;

            if (frame->rgb_data.frame_data != nullptr) {
                std::vector<WebSocketChannelPtr> rgb_targets;
                {
                    std::lock_guard<std::mutex> lock(g_ws_mutex);
                    for (auto const& channel : g_ws_clients) {
                        ClientContext *ctx = (ClientContext*)channel->ctx_;
                        if (ctx && ctx->cmdId == RGB && ctx->statusId == START) {
                            rgb_targets.push_back(channel);
                        }
                    }
                }

                if (!rgb_targets.empty()) {
                    // 直接传入 SDK 的帧信息进行打包发送
                    std::vector<unsigned char> pack = frame_pack(&frame->rgb_data, frame_id);
                    if (!pack.empty()) {
                        for (auto const& channel : rgb_targets) {
                            if (channel->isConnected() && channel->writeQueueSize() < 1024 * 1024) {
                                channel->send((const char*)pack.data(), pack.size(), WS_OPCODE_BINARY);
                            }
                        }
                    }
                }
            }
        }
#endif
    }

    printf("[OBSTACLE] 避障数据处理线程退出\n");
}

int main(int argc, char *argv[]){

    // 打印等级设置成"仅输出错误信息"
    int print_level = 2;
    DcSetInfoOutput(print_level, false, "");

    // 获取设备列表
    int dev_num = 0;
    LxDeviceInfo* dev_list = nullptr;
    DcGetDeviceList(&dev_list, &dev_num);

    // 打开设备并获取句柄
    DcHandle handle = 0;
    LxDeviceInfo dev_info;
    if (DcOpenDevice(OPEN_BY_IP, "127.0.0.1", &handle, &dev_info) != LX_SUCCESS) {
        printf("Open Device Failed\n");
        return -1;
    }
    g_handle = handle;

    DcSetBoolValue(handle, LX_BOOL_ENABLE_2D_STREAM, true);
    // depth和amp一并开启, 算法可能需要使用
    DcSetBoolValue(handle, LX_BOOL_ENABLE_3D_DEPTH_STREAM, true);
    DcSetBoolValue(handle, LX_BOOL_ENABLE_3D_AMP_STREAM, true);

    LxIntValueInfo val;
    DcGetIntValue(handle, LX_INT_CALCULATE_UP, &val);
    printf("当前计算上移值: %d\n", val.cur_value);
    DcSetIntValue(handle, LX_INT_CALCULATE_UP, 0); // 确保不上移, 算法才能使用
/*

//相机内置算法
typedef enum LX_ALGORITHM_MODE 
{
    MODE_ALL_OFF = 0,                 //关闭内置避障算法
    MODE_AVOID_OBSTACLE = 1,          //内置避障算法
    MODE_PALLET_LOCATE = 2,           //内置托盘对接算法
    MODE_VISION_LOCATION = 3,         //内置视觉定位算法
    MODE_AVOID_OBSTACLE2 = 4,         //内置避障算法V2
}LX_ALGORITHM_MODE;

*/
    DcGetIntValue(handle, LX_INT_ALGORITHM_MODE, &val);
    printf("当前算法模式: %d\n", val.cur_value);
    // 修改为obstacle-v2
    DcSetIntValue(handle, LX_INT_ALGORITHM_MODE, MODE_AVOID_OBSTACLE2);

// char *alg_params = nullptr;
// int ret = DcGetStringValue(handle, LX_STRING_ALGORITHM_PARAMS, &alg_params);
// if(ret == LX_SUCCESS && alg_params){
//     printf("当前算法参数: %s\n", alg_params);
// } else{
//     printf("获取算法参数失败\n");
// }


    // v1.2.0 不使用回调, 而是sdk轮询
    // DcRegisterFrameCallback(handle, CallbackFunc, nullptr);

    // 针对相机摆放在地面（镜头中心离地约120mm）、平视前方的推荐参数
    // 使用 R"(...)" 不需要续行符，不需要转义双引号
    std::string obstacle_json_param = R"({
        "R": [1, 0, 0, 0, 1, 0, 0, 0, 1],
        "T": [0, 500, 0],
        "ZoneIndex": 0,
        "Zones": {
            "0": {
                "DangerZone": [300, 1500, -1000, 1000, -480, 1000],
                "WarningZone": [1500, 3000, -1000, 1000, -480, 1000]
            }
        },
        "confidences": [0.3, 0.3, 0.3, 0.3, 0.3, 0.3, 0.3, 0.3, 0.3, 0.3, 0.3, 0.3, 0.3, 0.3, 0.3, 0.3, 0.3, 0.3, 0.3, 0.3],
        "debug": false,
        "semantics": true,
        "setDetectGroundPlane": [20, 1000, 50, 30, 200],
        "setDownsampling": [20, 20, 20],
        "setRadiusFilter": [-1, 1],
        "setRange": [0, 4000, -1200, 1200, -1000, 1500]
    })";

    auto ret = DcSetStringValue(handle, LX_STRING_ALGORITHM_PARAMS, obstacle_json_param.c_str());
    if (ret != LX_SUCCESS) {
        printf("下发 JSON 参数失败: %d\n", ret);
    }

    // 必须告诉相机：激活 JSON 里的 Zone 0
    int pobstacle_mode = 0; // 对应 JSON 里的 "ZoneIndex": 0
    LX_STATE state = DcSpecialControl(handle, "SetObstacleMode", (void*)&pobstacle_mode);
    if(state != LX_SUCCESS) printf("SetObstacleMode 失败!\n");

    // 尝试先完成其它, 再启流
    DcStartStream(handle);

    // 工作模式常开
    DcSetIntValue(handle, LX_INT_WORK_MODE, 1);

    // //修改避障参数，建议通过上位机LxCameraViewer修改。S2仅支持上位机修改！！！
    // //checkTC(DcSetStringValue(handle, LX_STRING_ALGORITHM_PARAMS, obstacle_json_param.c_str()));
    // //仅切换避障参数可以通过以下接口实现。S2需要上位机配置好每套参数后才能切换，否则无效
    // int pobstacle_mode = 1;
    // DcSpecialControl(handle, "SetObstacleMode", (void*)&pobstacle_mode);

#if 0
    // 给予足够的缓冲时间识别点云再重置
    // 强制重新识别地面位置
    std::this_thread::sleep_for(std::chrono::milliseconds(1000));

    // 此时前方是空旷地面，发出重置指令
    printf("[OBSTACLE] 触发地面对齐重置...\n");
    int dummy = 0;
    LX_STATE state = DcSpecialControl(handle, "ResetGround", (void*)&dummy);

    if (state == LX_SUCCESS) {
        printf("[OBSTACLE] 地面重置指令发送成功，请观察 groundPlane 是否变为 [0, 1, 0] 附近\n");
    } else {
        printf("[OBSTACLE] 重置指令失败: %d\n", state);
    }
#endif

    // 开启线程
    std::thread ws_thread(ws_threadFunc);
    // std::thread rgb_thread(rgb_threadFunc);
    // std::thread ai_thread(ai_threadFunc);
    std::thread obstacle_thread(obstacle_threadFunc);
    
    // 服务端等待按键驱动退出
printf("ver-hv started...\n");
    static char wait_key = '0';
    while(wait_key != 'q'){
        wait_key = getchar();
    }

    g_running = false; // 通知线程退出
    g_ws_server.stop(); // 停止 WebSocket 服务器

    // 回收线程
    if(ws_thread.joinable()) ws_thread.join();
    // if(rgb_thread.joinable()) rgb_thread.join();
    // if(ai_thread.joinable()) ai_thread.join();
    if(obstacle_thread.joinable()) obstacle_thread.join();

    // 设备关闭
printf("ver-hv stopped...\n");
    // DcUnregisterFrameCallback(handle);
    DcStopStream(handle);
    DcCloseDevice(handle);

    return 0;
}