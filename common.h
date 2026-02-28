#ifndef COMMON_H_
#define COMMON_H_

#include <iostream>
#include <vector>
#include <unordered_map>
#include <mutex>
#include <memory>
#include <atomic>
#include <cstring>
#include <unistd.h>
#include <sys/epoll.h>
#include <netinet/in.h>
#include <map>
#include <queue>
#include <condition_variable>
#include <iostream>

#include "lx_camera_api.h"
#include "lx_camera_define.h"
#include "lx_camera_application.h"

enum CmdId{
    INIT = 0,
    RGB = 1,
    AI = 2,
    OBSTACLE = 3
};

enum StatusId{
    EXIT = 0,
    START = 1,
    PAUSE = 2
};

struct ClientContext{
    int cmdId;
    int statusId; // 0:关闭连接, 1:开启连接并开启帧传输, 2:保持连接并暂停帧传输
    // std::mutex mtx;
};

/*
{"cmdId": 1, "statusId": 1} // 开启RGB传输
{ "cmdId": 1, "statusId": 2} // 暂停RGB传输但保持连接
{ "cmdId": 1, "statusId": 0} // 关闭RGB连接


*/

// 针对rgb和自定义ai
struct FrameWrapper{
    FrameDataInfo info; // width, height, timestamp等元信息
    std::vector<unsigned char> buffer; // 实际像素数据，自动管理内存

    FrameWrapper(){
        memset(&info, 0, sizeof(info));
    }

    void deepCopyFrom(const FrameDataInfo *src){
        if(!src || !src->frame_data){
            info.frame_data = nullptr;
            return;
        }

        // 先拷贝元信息
        info = *src;

        // 计算数据大小并分配内存
        // 确保frame_channel是正确的通道数（如RGB=3, Depth=1等）
        size_t data_size = src->frame_channel * src->frame_width * src->frame_height * sizeof(unsigned char);
        if(buffer.size() != data_size){
            buffer.resize(data_size);
        }

        // 拷贝像素数据
        std::memcpy(buffer.data(), src->frame_data, data_size);

        // 让info.frame_data指向我们自己的buffer
        info.frame_data = buffer.data();
    }

    // 拷贝赋值运算符 (用于 SafeBox 内部赋值)
    // std::vector 的默认赋值就是深拷贝，所以默认行为几乎够用
    // 但我们需要修正 info.frame_data 的指向
    FrameWrapper& operator=(const FrameWrapper& other) {
        if (this != &other) {
            info = other.info;
            buffer = other.buffer; // vector 深拷贝发生在这里
            
            // 修正指针：指向自己的 buffer，而不是 other 的 buffer
            if (!buffer.empty()) {
                info.frame_data = buffer.data();
            } else {
                info.frame_data = nullptr;
            }
        }
        return *this;
    }

    bool isValid() const {
        return info.frame_data != nullptr && info.frame_width > 0 && info.frame_height > 0;
    }
};

// 针对obstacle
struct ObstacleWrapper {
    LxAvoidanceOutput data;                 // 存储元数据（state, groundPlane, counts等）
    std::vector<LxPoint3dWithRGB> cloudBuffer; // 存储点云数据的实际内存
    std::vector<LxObstacleBox> boxBuffer;      // 存储障碍物Box的实际内存

    ObstacleWrapper() {
        std::memset(&data, 0, sizeof(data));
    }

    // 从 SDK 原始指针进行深拷贝
    void deepCopyFrom(const LxAvoidanceOutput* src) {
        if (!src) {
            std::memset(&data, 0, sizeof(data));
            cloudBuffer.clear();
            boxBuffer.clear();
            return;
        }

        // 1. 拷贝基本成员 (state, groundPlane, number_3d, number_box)
        data = *src;

        // 2. 处理点云数据 (cloud_output)
        if (src->number_3d > 0 && src->cloud_output != nullptr) {
            // 调整 vector 大小并拷贝数据
            cloudBuffer.assign(src->cloud_output, src->cloud_output + src->number_3d);
            // 修正指针，指向我们自己的 vector 内存
            data.cloud_output = cloudBuffer.data();
        } else {
            cloudBuffer.clear();
            data.cloud_output = nullptr;
            data.number_3d = 0;
        }

        // 3. 处理障碍物 Box 数据 (obstacleBoxs)
        if (src->number_box > 0 && src->obstacleBoxs != nullptr) {
            // 调整 vector 大小并拷贝数据
            boxBuffer.assign(src->obstacleBoxs, src->obstacleBoxs + src->number_box);
            // 修正指针，指向我们自己的 vector 内存
            data.obstacleBoxs = boxBuffer.data();
        } else {
            boxBuffer.clear();
            data.obstacleBoxs = nullptr;
            data.number_box = 0;
        }
    }

    // 拷贝赋值运算符：用于 SafeBox 的 set 和 copyTo
    ObstacleWrapper& operator=(const ObstacleWrapper& other) {
        if (this != &other) {
            // 1. 拷贝基础结构体
            data = other.data;

            // 2. 拷贝实际数据内容 (vector 会处理内存分配)
            cloudBuffer = other.cloudBuffer;
            boxBuffer = other.boxBuffer;

            // 3. 关键：重定向指针到【自己】的 buffer，否则会指向 other 的内存
            data.cloud_output = cloudBuffer.empty() ? nullptr : cloudBuffer.data();
            data.obstacleBoxs = boxBuffer.empty() ? nullptr : boxBuffer.data();
        }
        return *this;
    }

    // 辅助：检查是否有数据
    bool isValid() const {
        return data.number_3d > 0 || data.number_box > 0;
    }
};

// ---------------------------------------------------------
// 线程安全容器
// ---------------------------------------------------------
template <typename T>
class SafeBox {
private:
    T m_data;                 
    mutable std::mutex m_mtx; 

public:
    SafeBox() {}

    // 写入：触发 FrameWrapper 的 operator=，执行内存深拷贝
    void set(const T& newData) {
        std::lock_guard<std::mutex> lock(m_mtx);
        m_data = newData; 
    }

    // 读取：复制一份出来
    void copyTo(T& outData) const {
        std::lock_guard<std::mutex> lock(m_mtx);
        outData = m_data; 
    }

    // 检查是否有数据
    bool hasData() const {
        std::lock_guard<std::mutex> lock(m_mtx);
        return m_data.isValid();
    }
};

#endif // COMMON_H_