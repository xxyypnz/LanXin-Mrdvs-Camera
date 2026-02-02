#include <string>
#include <thread>
#include <cstdint>
#include <utility>
#include <iostream>
#include <atomic>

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

#include <json.hpp>
#include <jpeglib.h>
#include <png.h>
#include <opencv2/opencv.hpp>

#include "lx_camera_api.h"
#include "lx_camera_application.h"
#include "lx_camera_define.h"

#include "common.h"

#define PORT 5001
#define MAX_EVENTS 128
#define BUF_SIZE 1024

using json = nlohmann::json;

// @brief
// 如何处理客户端context的全局访问和线程上锁, 并考虑新连接的空间分配/断开连接的空间释放

std::unordered_map<int, std::shared_ptr<ClientContext>> g_client_map;
std::mutex g_map_mutex;             // 保护 map 的锁
std::atomic<int> g_connection_count(0); // 原子计数

void remove_client(int fd, int epoll_fd) {
    std::lock_guard<std::mutex> lock(g_map_mutex);
    auto it = g_client_map.find(fd);
    if (it != g_client_map.end()) {
        // 从 epoll 中移除
        epoll_ctl(epoll_fd, EPOLL_CTL_DEL, fd, NULL);
        // 从 map 中移除，shared_ptr 计数减一
        g_client_map.erase(it);
        g_connection_count--;
        std::cout << "[INFO] Client FD " << fd << " removed. Current count: " << g_connection_count << "\n";
    }
}

void update_client(ClientContext *ctx, const std::string& json_str) { // 建议改为 const 引用
    if (!ctx || json_str.empty()) {
        fprintf(stderr, "Error: Invalid context or empty JSON in %s\n", __func__);
        return;
    }

    try {
        auto j = json::parse(json_str);
        
        // 使用 .at() 结合 try-catch 是安全的，或者使用 .value(key, default)
        int cmdId = j.at("cmdId").get<int>();
        auto const& dst = j.at("dst");
        int devId = dst.at("devId").get<int>();
        int chnId = dst.at("chnId").get<int>();

        printf("[JSON] Received Cmd: %d, Dev: %d, Chn: %d\n", cmdId, devId, chnId);

        bool updated = false;
        int keyId = -1;

        switch (cmdId) {
            case CMD_CAMERA_START_SET: {
                keyId = j.at("status").get<int>();
                
                std::lock_guard<std::mutex> lock(ctx->mtx);
                ctx->cmdId = cmdId;
                ctx->devId = devId;
                ctx->chnId = chnId;
                ctx->keyId = keyId;
                updated = true;
                break; // 必须有 break
            }
            // case 其他指令...
            default:
                printf("[WARN] Unknown or unhandled CmdId: %d\n", cmdId);
                break;
        }

        if (updated) {
            // 访问 ctx->fd 时确保 ctx 依然有效
            printf("[UPDATE] Context updated for FD %d: Cmd: %d, Dev: %d, Chn: %d, Key: %d\n", 
                    ctx->fd, cmdId, devId, chnId, keyId);
        }

    } catch (const json::exception& e) {
        // 捕获所有 json 解析相关的异常（缺失字段、类型错误等）
        fprintf(stderr, "[ERROR] JSON parse error: %s | Data: %s\n", e.what(), json_str.c_str());
    } catch (const std::exception& e) {
        // 捕获其他标准异常
        fprintf(stderr, "[ERROR] Standard exception: %s\n", e.what());
    }
}

void svr_threadFunc() {
    int listen_fd, epoll_fd;
    struct sockaddr_in server_addr;
    struct epoll_event ev, events[MAX_EVENTS];

    listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    int opt = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family = AF_INET;
    server_addr.sin_addr.s_addr = INADDR_ANY;
    server_addr.sin_port = htons(PORT);

    bind(listen_fd, (struct sockaddr *)&server_addr, sizeof(server_addr));
    listen(listen_fd, 10);

    epoll_fd = epoll_create1(0);
    ev.events = EPOLLIN;
    ev.data.fd = listen_fd;
    epoll_ctl(epoll_fd, EPOLL_CTL_ADD, listen_fd, &ev);

    printf("Server started on port %d...\n", PORT);

    while (true) {
        int nfds = epoll_wait(epoll_fd, events, MAX_EVENTS, -1);
        for (int i = 0; i < nfds; ++i) {
            if (events[i].data.fd == listen_fd) {
                // --- 处理新连接 ---
                struct sockaddr_in client_addr;
                socklen_t client_len = sizeof(client_addr);
                int client_fd = accept(listen_fd, (struct sockaddr *)&client_addr, &client_len);
                
                if (client_fd != -1) {
                    // 创建上下文，使用 shared_ptr 管理
                    auto ctx = std::make_shared<ClientContext>(client_fd);
                    
                    {
                        std::lock_guard<std::mutex> lock(g_map_mutex);
                        g_client_map[client_fd] = ctx;
                        g_connection_count++;
                    }

                    // 注意：epoll_event.data 是一个 union
                    // 我们存入 ctx 指针，方便后续直接获取
                    ev.events = EPOLLIN | EPOLLET;
                    ev.data.ptr = ctx.get(); // 存入原始指针（注意生命周期由全局 map 维持）
                    
                    epoll_ctl(epoll_fd, EPOLL_CTL_ADD, client_fd, &ev);
                    printf("[SUCCESS] New connection! FD: %d, Total: %d\n", client_fd, (int)g_connection_count);
                }
            } else {
                // --- 处理现有连接数据 ---
                // 注意：这里 data.ptr 就是我们存入的 ClientContext 指针
                ClientContext* ctx = (ClientContext*)events[i].data.ptr;
                int current_fd = ctx->fd;

                if (events[i].events & EPOLLIN) {
                    char buf[BUF_SIZE];
                    ssize_t n = read(current_fd, buf, sizeof(buf) - 1);
                    
                    if (n <= 0) {
                        // 客户端断开或出错
                        if(n == 0){
                            printf("Client on FD %d disconnected. \n", current_fd);
                        }
                        else perror("read error");

                        remove_client(current_fd, epoll_fd);
                    } else {
                        buf[n] = '\0';
                        std::string json_str(buf);
                        try{
                            // 解析字段和更新客户端上下文
                            update_client(ctx, json_str);

                        }catch (json::parse_error& e) {
                            fprintf(stderr, "[ERROR] JSON Parse failed: %s\n", e.what());
                        } catch (json::out_of_range& e) {
                            fprintf(stderr, "[ERROR] Missing required field: %s\n", e.what());
                        } catch (std::exception& e) {
                            fprintf(stderr, "[ERROR] General error: %s\n", e.what());
                        }
                        
                        
                    }
                }
            }
        }
    }
}

// @brief
// 如何封装帧数据, 让CallbackFunc快速安全拷贝帧到全局变量中, 后续交给功能线程处理

/* 全局变量区：使用 FrameWrapper */
SafeBox<FrameWrapper> g_depth_data;
SafeBox<FrameWrapper> g_amp_data;
SafeBox<FrameWrapper> g_rgb_data;
SafeBox<FrameWrapper> g_app_data;

void CallbackFunc(FrameInfo *frame, void *usr_data){
    if(frame->frame_state != LX_SUCCESS || frame == nullptr){
        printf("%s error\n", __func__);
        return;
    }

    // ------------------------------------------
    // 关键修正：在此处进行深拷贝
    // ------------------------------------------
    
    // // 1. 处理 Depth (假设是 16位 unsigned short -> 2字节)
    // if (frame->depth_data.frame_data) {
    //     FrameWrapper depth_wrapper;
    //     depth_wrapper.deepCopyFrom(&frame->depth_data, 2);
    //     g_depth_data.set(depth_wrapper);
    // }

    // // 2. 处理 Amp (假设是 8位 -> 1字节，或者是 2字节，请根据实际情况修改)
    // if (frame->amp_data.frame_data) {
    //     FrameWrapper amp_wrapper;
    //     // 注意：如果 amp 是 8位灰度，这里填1；如果是16位，填2
    //     // 代码里你用了 CV_8UC1，所以这里假设是 1
    //     amp_wrapper.deepCopyFrom(&frame->amp_data, 1);
    //     g_amp_data.set(amp_wrapper);
    // }

    // 3. 处理 RGB (通常是 24位 -> 3字节)
    if (frame->rgb_data.frame_data) {
        FrameWrapper rgb_wrapper;
        rgb_wrapper.deepCopyFrom(&frame->rgb_data, 3);
        g_rgb_data.set(rgb_wrapper);
    }

    // g_app_data ...
}

// ---------------------------------------------------------
// 图像处理工具函数
// ---------------------------------------------------------

std::vector<unsigned char> encode_jpeg_memory(FrameDataInfo* frame) {
    if (!frame || !frame->frame_data || frame->frame_width <= 0 || frame->frame_height <= 0) {
        printf("error in func: %s\n", __func__);
        return {};
    }

    unsigned long jpeg_length = 0;
    unsigned char *jpeg_output = nullptr;

    struct jpeg_compress_struct cinfo;
    struct jpeg_error_mgr jerr;
    cinfo.err = jpeg_std_error(&jerr);
    
    jpeg_create_compress(&cinfo);
    // 将压缩后的数据输出到内存中，jpeg_mem_dest 会自动分配内存
    jpeg_mem_dest(&cinfo, &jpeg_output, &jpeg_length);

    cinfo.image_width = frame->frame_width;
    cinfo.image_height = frame->frame_height;
    cinfo.input_components = 3;         // RGB 3通道
    cinfo.in_color_space = JCS_RGB; 
    
    jpeg_set_defaults(&cinfo);
    jpeg_set_quality(&cinfo, 80, TRUE); // 设置压缩质量
    jpeg_start_compress(&cinfo, TRUE);

    int row_stride = frame->frame_width * 3;
    JSAMPROW row_pointer[1];
    
    unsigned char* raw_data = (unsigned char*)frame->frame_data;
    // 逐行写入数据
    while(cinfo.next_scanline < cinfo.image_height){
        row_pointer[0] = &raw_data[cinfo.next_scanline * row_stride];
        jpeg_write_scanlines(&cinfo, row_pointer, 1);
    }

    jpeg_finish_compress(&cinfo);
    jpeg_destroy_compress(&cinfo);

    // 将 libjpeg 分配的内存转移到 std::vector，并手动释放原始指针
    std::vector<unsigned char> result;
    if (jpeg_output && jpeg_length > 0) {
        result.assign(jpeg_output, jpeg_output + jpeg_length);
        free(jpeg_output); // 必须 free，因为 jpeg_mem_dest 内部使用的是 malloc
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
        send_data.push_back((unsigned char)((val >> 24) & 0xFF));
        send_data.push_back((unsigned char)((val >> 16) & 0xFF));
        send_data.push_back((unsigned char)((val >> 8) & 0xFF));
        send_data.push_back((unsigned char)((val ) & 0xFF));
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

// ---------------------------------------------------------
// 线程函数
// ---------------------------------------------------------

// 功能线程的全局运行控制
std::atomic<bool> g_is_running{true};

void rgb_threadFunc() {
    printf("启动线程: %s\n", __func__);
    
    FrameWrapper local_rgb_wrapper;
    int rgb_frame_id = 0;
    uint64_t last_ts = 0;

    while (g_is_running) {
        // 1. 获取最新数据
        g_rgb_data.copyTo(local_rgb_wrapper);

        if (local_rgb_wrapper.info.frame_data == nullptr) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }

        // 2. 去重检测
        if (local_rgb_wrapper.info.sensor_timestamp == last_ts) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }
        last_ts = local_rgb_wrapper.info.sensor_timestamp;
        rgb_frame_id++;

        // 3. 编码与打包
        std::vector<unsigned char> rgb_pack = frame_pack(&local_rgb_wrapper.info, rgb_frame_id);
        if (rgb_pack.empty()) continue;

        // 4. 筛选目标客户端
        // 使用局部容器存储 shared_ptr，避免在发送数据时长时间锁定全局 Map
        std::vector<std::shared_ptr<ClientContext>> targets;
        {
            std::lock_guard<std::mutex> map_lock(g_map_mutex); // 锁定全局 Map
            for (auto const& [fd, ctx_ptr] : g_client_map) {
                // 锁定单个客户端上下文检查业务条件
                std::lock_guard<std::mutex> ctx_lock(ctx_ptr->mtx);
                
                // 业务过滤条件：
                // 1. 对应命令 ID 为 2002
                // 2. 对应 JSON 中的 chnId == 2
                // 3. 对应 JSON 中的 status == 1 (开启状态)
                if (ctx_ptr->cmdId == 2002 && ctx_ptr->chnId == 2 && ctx_ptr->keyId == 1) {
                    targets.push_back(ctx_ptr);
                }
            }
        }

        // 5. 执行发送 (在全局锁之外执行，防止网络阻塞拖慢服务器)
        for (auto& ctx : targets) {
            ssize_t sent = send(ctx->fd, rgb_pack.data(), rgb_pack.size(), MSG_NOSIGNAL);
            if (sent == -1) {
                if (errno == EPIPE || errno == ECONNRESET) {
                    // 这里不需要处理 remove_client，epoll 线程在 read 时会发现断开
                    printf("[DEBUG] Send failed to FD %d (client closed)\n", ctx->fd);
                }
            }
        }
    }
}

// @brief
// 入口函数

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

    // 只开启rgb图方便检查
    DcSetBoolValue(handle, LX_BOOL_ENABLE_2D_STREAM, true);

    // 启流
    DcStartStream(handle);

    // 注册回调
    DcRegisterFrameCallback(handle, CallbackFunc, nullptr);

    // 开启服务端线程和功能线程
    std::thread svr_thread(svr_threadFunc);
    std::thread rgb_thread(rgb_threadFunc);

    // 服务端等待按键驱动退出
printf("ver-C++ started...\n");
    static char wait_key = '0';
    while(wait_key != 'q'){
        wait_key = getchar();
    }

    // 回收所有线程
    if(svr_thread.joinable()) svr_thread.join();
    if(rgb_thread.joinable()) rgb_thread.join();

    // 设备关闭
printf("ver-C++ stopped...\n");
    DcUnregisterFrameCallback(handle);
    DcStopStream(handle);
    DcCloseDevice(handle);

    return 0;
}