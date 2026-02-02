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
#include <iostream>
#include "lx_camera_define.h"

// ---------------------------------------------------------
// 核心修复：数据包装器 (实现深拷贝)
// ---------------------------------------------------------
struct FrameWrapper {
    FrameDataInfo info;                 // 存储元数据 (宽、高、时间戳)
    std::vector<unsigned char> buffer;  // 存储实际像素数据 (自动管理内存)

    FrameWrapper() {
        memset(&info, 0, sizeof(info));
    }

    // 从 SDK 的指针深拷贝数据
    void deepCopyFrom(const FrameDataInfo* src, int bytes_per_pixel) {
        if (!src || !src->frame_data) {
            info.frame_data = nullptr;
            return;
        }
        
        // 1. 拷贝元数据
        info = *src;

        // 2. 计算大小并重新分配内存 (如果需要)
        size_t data_size = src->frame_width * src->frame_height * bytes_per_pixel * sizeof(unsigned char);
        if (buffer.size() != data_size) {
            buffer.resize(data_size);
        }

        // 3. 拷贝像素数据
        std::memcpy(buffer.data(), src->frame_data, data_size);

        // 4. 重要：将 info 里的指针指向我们自己的 buffer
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
        return m_data.info.frame_data != nullptr && m_data.info.frame_width > 0;
    }
};

struct FrameHeader {
    uint32_t magic;      // 幻数，固定为 0xDEADBEEF
    uint32_t frame_id;   // 序列号
    uint64_t timestamp;  // 时间戳
    uint32_t data_size;  // 后续负载大小
};

struct ClientContext{
    int fd;
    int cmdId;
    int devId;
    int chnId;
    int keyId;
    std::mutex mtx;

    ClientContext(int f): fd(f), cmdId(-1), devId(-1), chnId(-1), keyId(-1){}
    ~ClientContext(){
        if(fd != -1){
            close(fd);
            std::cout << "[DEBUG] Memory freed and FD " << fd << " closed.\n";
        }
    }
};

// 通信命令字枚举类型
enum CMD{
    CMD_CAMERA_MODE_SET             = 2000,     // 摄像头2D模式设置{"cmdId": 2000,"dst": {"devId": 1,"chnId": 1},"mode": 1}   mode 0: 自动, 1: 手动
    CMD_CAMERA_MODE_SET_RES         = 2001,     // 摄像头2D模式设置响应{"cmdId": 2001,"dst": {"devId": 1,"chnId": 1},"mode": 1}
    CMD_CAMERA_START_SET            = 2002,     // 摄像头启动/停止/复位设置{"cmdId": 2002,"dst": {"devId": 1,"chnId": 1},"status": 1}
    CMD_CAMERA_START_SET_RES        = 2003,     // 摄像头启动/停止/复位设置响应{"cmdId": 2003,"dst": {"devId": 1,"chnId": 1},"status": 1}
    CMD_CAMERA_PARA_SET             = 2004,     // 摄像头2D参数设置，目前硬件不支持亮度，对比度，饱和度设置，故只能对曝光、增益进行设置{"cmdId": 2004,"dst": {"devId": 1,"chnId": 1},"vPara":{"bri":100,"cnt":80,"sat":90,"exp": 50,"gai":80}}
    CMD_CAMERA_PARA_SET_RES         = 2005,     // 摄像头2D参数设置响应{"cmdId": 2005,"dst": {"devId": 1,"chnId": 1},"weather": {"name":"晴天","value":"待定"}, "vPara":{"bri":100,"cnt":80,"sat":90,"exp": 50}}
    CMD_CAMERA_RESOLUTION_SET       = 2006,     // 摄像头分辨率设置，3D图像向2D图像分辨率对齐;0：1*1; 1：2*2；2：4*4  {"cmdId": 2006,"dst": {"devId": 1,"chnId": 1},"resolution": 1}
    CMD_CAMERA_RESOLUTION_SET_RES   = 2007,     // 摄像头分辨率设置响应{"cmdId": 2007,"dst": {"devId": 1,"chnId": 1},"resolution": 1}
    CMD_CAMERA_AUTOEXPLEVEL_SET     = 2008,     // 摄像头2D自动曝光级别设置{"cmdId": 2008,"dst": {"devId": 1,"chnId": 1},"autoexplevel": 1}
    CMD_CAMERA_AUTOEXPLEVEL_SET_RES = 2009,     // 摄像头2D自动曝光级别设置响应{"cmdId": 2009,"dst": {"devId": 1,"chnId": 1},"autoExpLevel": 1}
    CMD_CAMERA_AUTOEXP_SET          = 2010,     // 摄像头自动曝光设置{"cmdId": 2010,"dst": {"devId": 1,"chnId": 2},"autoExp": 1}  autoExp: 0: 手动（关闭自动曝光）1：自动
    CMD_CAMERA_AUTOEXP_SET_RES      = 2011,     // 摄像头自动曝光设置响应{"cmdId": 2011,"dst": {"devId": 1,"chnId": 1},"autoExp": 1}
    CMD_CAMERA_3DMODE_SET           = 2012,     // 摄像头3D模式设置{"cmdId": 2012,"dst": {"devId": 1,"chnId": 1},"mode": 1}   mode 0: 自动, 1: 手动
    CMD_CAMERA_3DMODE_SET_RES       = 2013,     // 摄像头3D模式设置响应{"cmdId": 2013,"dst": {"devId": 1,"chnId": 1},"mode": 1}
    CMD_CAMERA_3DPARA_SET           = 2014,     // 摄像头3D参数设置，目前硬件不支持亮度，对比度，饱和度设置，故只能对曝光、增益进行设置{"cmdId": 2004,"dst": {"devId": 1,"chnId": 1},"vPara":{"bri":100,"cnt":80,"sat":90,"exp": 50,"gai":80}}
    CMD_CAMERA_3DPARA_SET_RES       = 2015,     // 摄像头3D参数设置响应{"cmdId": 2005,"dst": {"devId": 1,"chnId": 1},"weather": {"name":"晴天","value":"待定"}, "vPara":{"bri":100,"cnt":80,"sat":90,"exp": 50}}
    CMD_CAMERA_3DAUTOEXPLEVEL_SET   = 2016,     // 摄像头3D自动曝光级别设置{"cmdId": 2008,"dst": {"devId": 1,"chnId": 1},"autoexplevel": 1}
    CMD_CAMERA_3DAUTOEXPLEVEL_SET_RES= 2017,    // 摄像头3D自动曝光级别设置响应{"cmdId": 2009,"dst": {"devId": 1,"chnId": 1},"autoExpLevel": 1}
    CMD_CAMERA_3D_UNDISTORT_EN_SET  = 2018,     // 摄像头3D图像反畸变使能设置{"cmdId": 2018,"dst": {"devId": 1,"chnId": 1},"undistort": 1}  undistort: 0: 关闭，1：开启
    CMD_CAMERA_3D_UNDISTORT_EN_SET_RES= 2019,   // 摄像头3D图像反畸变使能设置响应{"cmdId": 2019,"dst": {"devId": 1,"chnId": 1},"undistort": 1}

    CMD_IMAG_TPYE_SET               = 2020,     // 获取摄像头图像类型设置：0 深度图，1，强度图，2，RGB图，3，APP图，4，AI处理后图 {"cmdId": 2020,"dst": {"devId": 1,"chnId": 1}}
    CMD_IMAG_TPYE_SET_RES           = 2021,     // 获取摄像头图像类型设置响应{"cmdId": 2021,"dst": {"devId": 1,"chnId": 1}}
    CMD_AI_PICKSEQ_SET              = 2040,     // 采摘序列请求设置  {"cmdId": 2040,"dst": {"devId": 1,"chnId": 1}, "pickSeq": "xxx"}
    CMD_AI_PICKSEQ_SET_RES          = 2041,     // 采摘序列请求设置响应{"cmdId": 2041,"dst": {"devId": 1,"chnId": 1}, "pickSeq": "xxx"}
    CMD_AI_MODEL_SET                = 2042,     // 推理模型设置     {"cmdId": 2042,"dst": {"devId": 1,"chnId": 1}, "model": 0}
    CMD_AI_MODEL_SET_RES            = 2043,     // 推理模型设置响应{"cmdId": 2043,"dst": {"devId": 1,"chnId": 1}, "model": 0}
    CMD_SYS_IP_GET                  = 2044,     // 获取系统IP地址   {"cmdId": 2044,"dst": {"devId": 1,"chnId": 1}}
    CMD_SYS_IP_GET_RES              = 2045,     // 获取系统IP地址响应{"cmdId": 2045,"dst": {"devId": 1,"chnId": 1}, "IP": "xxx"}
    CMD_DISP_INFO_SET               = 2060,     // 摄像头滚动信息显示设置  {"cmdId": 2060,"dst": {"devId": 1,"chnId": 1}}
    CMD_DISP_INFO_SET_RES           = 2061,     // 摄像头滚动信息显示设置响应{"cmdId": 2002,"dst": {"devId": 1,"chnId": 1}, "disp":"xxx"}
    CMD_ERR_INFO_REQ                = 2062,     // 错误信息请求  {"cmdId": 2062,"dst": {"devId": 1,"chnId": 1}}
    CMD_ERR_INFO_REQ_RES            = 2063      // 错误信息请求响应{"cmdId": 2063,"dst": {"devId": 1,"chnId": 1}, "err": "xxx"}
};

#endif