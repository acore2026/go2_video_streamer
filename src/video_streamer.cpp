#include "video_streamer.hpp"
#include <iostream>
#include <chrono>
#include <cstring>
#include <unistd.h>
#include <fcntl.h>
#include <sys/types.h>
#include <errno.h>

namespace go2_video {

// 协议魔数
static const uint8_t TCP_MAGIC[4] = {0x47, 0x4F, 0x32, 0x56}; // "GO2V"
static const uint8_t UDP_MAGIC[2] = {0x47, 0x56}; // "GV"

// UDP 分包大小 (小于典型 MTU 1500)
static constexpr size_t UDP_PACKET_SIZE = 1400;

VideoStreamer::VideoStreamer()
    : socket_fd_(-1)
    , connected_(false)
    , running_(false)
    , frames_received_(0)
    , frames_sent_(0)
    , frames_dropped_(0)
    , bytes_sent_(0)
    , start_time_ms_(0) {
    memset(&server_addr_, 0, sizeof(server_addr_));
}

VideoStreamer::~VideoStreamer() {
    Stop();
}

bool VideoStreamer::Initialize(const std::string& network_interface,
                                const std::string& server_ip,
                                int server_port,
                                TransportMode mode,
                                VideoResolution resolution) {
    network_interface_ = network_interface;
    server_ip_ = server_ip;
    server_port_ = server_port;
    mode_ = mode;
    resolution_ = resolution;

    // 初始化 DDS ChannelFactory
    unitree::robot::ChannelFactory::Instance()->Init(0, network_interface);

    // 创建视频订阅者
    const std::string video_topic = "rt/frontvideodata";
    video_subscriber_.reset(new VideoSubscriber(video_topic));
    video_subscriber_->InitChannel(
        std::bind(&VideoStreamer::OnVideoData, this, std::placeholders::_1), 1);

    std::cout << "[VideoStreamer] Initialized with:"
              << "\n  Network: " << network_interface
              << "\n  Server: " << server_ip << ":" << server_port
              << "\n  Mode: " << (mode == TransportMode::TCP ? "TCP" : "UDP")
              << "\n  Resolution: " << (resolution == VideoResolution::RES_720P ? "720p" :
                                        resolution == VideoResolution::RES_360P ? "360p" : "180p")
              << std::endl;

    return true;
}

bool VideoStreamer::Start() {
    // 连接服务器
    if (mode_ == TransportMode::TCP) {
        if (!ConnectTCP()) {
            return false;
        }
    } else {
        if (!ConnectUDP()) {
            return false;
        }
    }

    running_ = true;
    start_time_ms_ = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();

    // 启动发送线程
    send_thread_ = std::thread(&VideoStreamer::SendThreadFunc, this);

    std::cout << "[VideoStreamer] Started" << std::endl;
    return true;
}

void VideoStreamer::Stop() {
    running_ = false;
    queue_cv_.notify_all();

    if (send_thread_.joinable()) {
        send_thread_.join();
    }

    Disconnect();

    // 释放订阅者
    video_subscriber_.reset();

    std::cout << "[VideoStreamer] Stopped" << std::endl;
}

void VideoStreamer::OnVideoData(const void* message) {
    const auto* video_data = static_cast<const unitree_go::msg::dds_::Go2FrontVideoData_*>(message);

    // 根据配置选择分辨率
    const std::vector<uint8_t>* video_buffer = nullptr;
    uint32_t frame_type = 0;

    switch (resolution_) {
        case VideoResolution::RES_720P:
            video_buffer = &video_data->video720p();
            frame_type = 1;
            break;
        case VideoResolution::RES_360P:
            video_buffer = &video_data->video360p();
            frame_type = 2;
            break;
        case VideoResolution::RES_180P:
            video_buffer = &video_data->video180p();
            frame_type = 3;
            break;
    }

    if (!video_buffer || video_buffer->empty()) {
        return;
    }

    frames_received_++;

    // 构造帧
    VideoFrame frame;
    frame.timestamp = video_data->time_frame();
    frame.frame_type = frame_type;
    frame.data = *video_buffer;

    // 放入队列（如果队列满则丢弃最旧的帧）
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        if (frame_queue_.size() >= MAX_QUEUE_SIZE) {
            frame_queue_.pop();
            frames_dropped_++;
        }
        frame_queue_.push(std::move(frame));
    }
    queue_cv_.notify_one();
}

void VideoStreamer::SendThreadFunc() {
    while (running_) {
        VideoFrame frame;

        // 从队列取帧
        {
            std::unique_lock<std::mutex> lock(queue_mutex_);
            queue_cv_.wait(lock, [this] { return !frame_queue_.empty() || !running_; });

            if (!running_) break;

            frame = std::move(frame_queue_.front());
            frame_queue_.pop();
        }

        // 发送帧
        bool sent = false;
        if (mode_ == TransportMode::TCP) {
            sent = SendFrameTCP(frame);
        } else {
            sent = SendFrameUDP(frame);
        }

        if (sent) {
            frames_sent_++;
            bytes_sent_ += frame.data.size();
        }
    }
}

bool VideoStreamer::SendFrameTCP(const VideoFrame& frame) {
    if (socket_fd_ < 0 || !connected_) {
        return false;
    }

    // TCP 帧格式: [魔数4B][类型1B][长度4B][时间戳8B][数据N B]
    const size_t header_size = 4 + 1 + 4 + 8;
    const size_t total_size = header_size + frame.data.size();

    std::vector<uint8_t> packet(total_size);
    size_t offset = 0;

    // 魔数
    memcpy(packet.data() + offset, TCP_MAGIC, 4);
    offset += 4;

    // 帧类型
    packet[offset++] = static_cast<uint8_t>(frame.frame_type);

    // 数据长度（大端）
    uint32_t data_len = htonl(static_cast<uint32_t>(frame.data.size()));
    memcpy(packet.data() + offset, &data_len, 4);
    offset += 4;

    // 时间戳（大端）
    uint64_t timestamp_be = htobe64(frame.timestamp);
    memcpy(packet.data() + offset, &timestamp_be, 8);
    offset += 8;

    // 数据
    memcpy(packet.data() + offset, frame.data.data(), frame.data.size());

    // 发送（确保全部发送）
    size_t sent = 0;
    while (sent < total_size) {
        ssize_t n = send(socket_fd_, packet.data() + sent, total_size - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                usleep(1000);
                continue;
            }
            std::cerr << "[VideoStreamer] TCP send error: " << strerror(errno) << std::endl;
            connected_ = false;
            return false;
        }
        sent += n;
    }

    return true;
}

bool VideoStreamer::SendFrameUDP(const VideoFrame& frame) {
    if (socket_fd_ < 0) {
        return false;
    }

    // UDP 分包发送
    static uint16_t sequence_num = 0;
    sequence_num++;

    const size_t header_size = 2 + 2 + 8 + 2 + 2 + 1; // 魔数 + 序列号 + 时间戳 + 包序号 + 总包数 + 帧类型
    const size_t payload_size = UDP_PACKET_SIZE - header_size;
    const size_t total_packets = (frame.data.size() + payload_size - 1) / payload_size;

    if (total_packets > 65535) {
        std::cerr << "[VideoStreamer] Frame too large for UDP" << std::endl;
        return false;
    }

    uint16_t packet_index = 0;
    size_t data_offset = 0;

    while (data_offset < frame.data.size()) {
        size_t chunk_size = std::min(payload_size, frame.data.size() - data_offset);
        size_t packet_size = header_size + chunk_size;

        std::vector<uint8_t> packet(packet_size);
        size_t offset = 0;

        // 魔数
        memcpy(packet.data() + offset, UDP_MAGIC, 2);
        offset += 2;

        // 帧序列号（大端）
        uint16_t seq_be = htons(sequence_num);
        memcpy(packet.data() + offset, &seq_be, 2);
        offset += 2;

        // 时间戳（大端）
        uint64_t timestamp_be = htobe64(frame.timestamp);
        memcpy(packet.data() + offset, &timestamp_be, 8);
        offset += 8;

        // 包序号（大端）
        uint16_t index_be = htons(packet_index);
        memcpy(packet.data() + offset, &index_be, 2);
        offset += 2;

        // 总包数（大端）
        uint16_t total_be = htons(static_cast<uint16_t>(total_packets));
        memcpy(packet.data() + offset, &total_be, 2);
        offset += 2;

        // 帧类型
        packet[offset++] = static_cast<uint8_t>(frame.frame_type);

        // 数据
        memcpy(packet.data() + offset, frame.data.data() + data_offset, chunk_size);

        // 发送
        ssize_t n = sendto(socket_fd_, packet.data(), packet_size, 0,
                           (struct sockaddr*)&server_addr_, sizeof(server_addr_));
        if (n < 0) {
            if (errno != EAGAIN && errno != EWOULDBLOCK) {
                std::cerr << "[VideoStreamer] UDP send error: " << strerror(errno) << std::endl;
                return false;
            }
        }

        data_offset += chunk_size;
        packet_index++;
    }

    return true;
}

bool VideoStreamer::ConnectTCP() {
    socket_fd_ = socket(AF_INET, SOCK_STREAM, 0);
    if (socket_fd_ < 0) {
        std::cerr << "[VideoStreamer] Failed to create TCP socket: " << strerror(errno) << std::endl;
        return false;
    }

    // 设置发送缓冲区大小
    int send_buf_size = 2 * 1024 * 1024; // 2MB
    setsockopt(socket_fd_, SOL_SOCKET, SO_SNDBUF, &send_buf_size, sizeof(send_buf_size));

    // 设置 TCP_NODELAY 降低延迟
    int flag = 1;
    setsockopt(socket_fd_, IPPROTO_TCP, TCP_NODELAY, &flag, sizeof(flag));

    server_addr_.sin_family = AF_INET;
    server_addr_.sin_port = htons(server_port_);
    inet_pton(AF_INET, server_ip_.c_str(), &server_addr_.sin_addr);

    std::cout << "[VideoStreamer] Connecting to " << server_ip_ << ":" << server_port_ << "..." << std::endl;

    if (connect(socket_fd_, (struct sockaddr*)&server_addr_, sizeof(server_addr_)) < 0) {
        std::cerr << "[VideoStreamer] TCP connect failed: " << strerror(errno) << std::endl;
        close(socket_fd_);
        socket_fd_ = -1;
        return false;
    }

    connected_ = true;
    std::cout << "[VideoStreamer] TCP connected" << std::endl;
    return true;
}

bool VideoStreamer::ConnectUDP() {
    socket_fd_ = socket(AF_INET, SOCK_DGRAM, 0);
    if (socket_fd_ < 0) {
        std::cerr << "[VideoStreamer] Failed to create UDP socket: " << strerror(errno) << std::endl;
        return false;
    }

    // 设置发送缓冲区大小
    int send_buf_size = 2 * 1024 * 1024; // 2MB
    setsockopt(socket_fd_, SOL_SOCKET, SO_SNDBUF, &send_buf_size, sizeof(send_buf_size));

    server_addr_.sin_family = AF_INET;
    server_addr_.sin_port = htons(server_port_);
    inet_pton(AF_INET, server_ip_.c_str(), &server_addr_.sin_addr);

    std::cout << "[VideoStreamer] UDP ready to send to " << server_ip_ << ":" << server_port_ << std::endl;
    return true;
}

void VideoStreamer::Disconnect() {
    connected_ = false;
    if (socket_fd_ >= 0) {
        close(socket_fd_);
        socket_fd_ = -1;
    }
}

void VideoStreamer::PrintStats() {
    uint64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();

    double elapsed_sec = (now - start_time_ms_) / 1000.0;
    if (elapsed_sec < 0.001) elapsed_sec = 0.001;

    double fps = frames_sent_.load() / elapsed_sec;
    double bitrate_mbps = (bytes_sent_.load() * 8.0 / 1000000.0) / elapsed_sec;

    std::cout << "\n========== Video Streamer Stats =========="
              << "\n  Runtime: " << elapsed_sec << " s"
              << "\n  Frames received: " << frames_received_.load()
              << "\n  Frames sent: " << frames_sent_.load()
              << "\n  Frames dropped: " << frames_dropped_.load()
              << "\n  FPS: " << fps
              << "\n  Bitrate: " << bitrate_mbps << " Mbps"
              << "\n  Queue size: " << frame_queue_.size() << "/" << MAX_QUEUE_SIZE
              << "\n==========================================\n" << std::endl;
}

} // namespace go2_video
