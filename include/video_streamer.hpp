#ifndef VIDEO_STREAMER_HPP
#define VIDEO_STREAMER_HPP

#include <string>
#include <vector>
#include <thread>
#include <atomic>
#include <queue>
#include <mutex>
#include <condition_variable>
#include <cstdint>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

// 宇树 SDK
#include <unitree/robot/channel/channel_subscriber.hpp>
#include <unitree/idl/go2/Go2FrontVideoData_.hpp>

namespace go2_video {

// 传输模式
enum class TransportMode {
    TCP,
    UDP
};

// 视频分辨率
enum class VideoResolution {
    RES_720P = 1,
    RES_360P = 2,
    RES_180P = 3
};

// 视频帧数据
struct VideoFrame {
    uint64_t timestamp;
    uint32_t frame_type;  // 1=720p, 2=360p, 3=180p
    std::vector<uint8_t> data;
};

// 视频流发送器
class VideoStreamer {
public:
    VideoStreamer();
    ~VideoStreamer();

    // 初始化
    bool Initialize(const std::string& network_interface,
                    const std::string& server_ip,
                    int server_port,
                    TransportMode mode,
                    VideoResolution resolution = VideoResolution::RES_720P);

    // 启动/停止
    bool Start();
    void Stop();

    // 统计信息
    void PrintStats();

private:
    // DDS 视频数据回调
    void OnVideoData(const void* message);

    // 网络发送线程
    void SendThreadFunc();

    // TCP 发送帧
    bool SendFrameTCP(const VideoFrame& frame);

    // UDP 发送帧（RTP-like）
    bool SendFrameUDP(const VideoFrame& frame);

    // 连接管理
    bool ConnectTCP();
    bool ConnectUDP();
    void Disconnect();

private:
    // 配置
    std::string network_interface_;
    std::string server_ip_;
    int server_port_;
    TransportMode mode_;
    VideoResolution resolution_;

    // DDS 订阅
    using VideoSubscriber = unitree::robot::ChannelSubscriber<unitree_go::msg::dds_::Go2FrontVideoData_>;
    std::unique_ptr<VideoSubscriber> video_subscriber_;

    // 网络
    int socket_fd_;
    struct sockaddr_in server_addr_;
    std::atomic<bool> connected_;

    // 发送队列
    std::queue<VideoFrame> frame_queue_;
    std::mutex queue_mutex_;
    std::condition_variable queue_cv_;
    static constexpr size_t MAX_QUEUE_SIZE = 30;  // 最大缓冲帧数

    // 线程
    std::thread send_thread_;
    std::atomic<bool> running_;

    // 统计
    std::atomic<uint64_t> frames_received_;
    std::atomic<uint64_t> frames_sent_;
    std::atomic<uint64_t> frames_dropped_;
    std::atomic<uint64_t> bytes_sent_;
    uint64_t start_time_ms_;
};

} // namespace go2_video

#endif // VIDEO_STREAMER_HPP
