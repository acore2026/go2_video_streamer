#include <iostream>
#include <csignal>
#include <cstring>
#include <thread>
#include <chrono>
#include <atomic>
#include "video_streamer.hpp"

using namespace go2_video;

static std::atomic<bool> g_running(true);

void SignalHandler(int sig) {
    std::cout << "\nReceived signal " << sig << ", shutting down..." << std::endl;
    g_running = false;
}

void PrintUsage(const char* program) {
    std::cout << "Usage: " << program << " <network_interface> <server_ip> <server_port> [mode] [resolution]\n"
              << "\nArguments:\n"
              << "  network_interface   Network interface name (e.g., eth0, wlan0)\n"
              << "  server_ip           Server IP address\n"
              << "  server_port         Server port number\n"
              << "  mode                Transport mode: tcp (default) or udp\n"
              << "  resolution          Video resolution: 720p (default), 360p, or 180p\n"
              << "\nExamples:\n"
              << "  " << program << " eth0 192.168.1.100 8080\n"
              << "  " << program << " wlan0 192.168.1.100 8080 tcp 720p\n"
              << "  " << program << " eth0 192.168.1.100 8080 udp 360p\n";
}

int main(int argc, char** argv) {
    // 参数检查
    if (argc < 4) {
        PrintUsage(argv[0]);
        return 1;
    }

    const char* network_interface = argv[1];
    const char* server_ip = argv[2];
    int server_port = std::atoi(argv[3]);

    if (server_port <= 0 || server_port > 65535) {
        std::cerr << "Error: Invalid port number" << std::endl;
        return 1;
    }

    // 解析传输模式
    TransportMode mode = TransportMode::TCP;
    if (argc >= 5) {
        if (std::strcmp(argv[4], "udp") == 0) {
            mode = TransportMode::UDP;
        } else if (std::strcmp(argv[4], "tcp") != 0) {
            std::cerr << "Error: Mode must be 'tcp' or 'udp'" << std::endl;
            return 1;
        }
    }

    // 解析分辨率
    VideoResolution resolution = VideoResolution::RES_720P;
    if (argc >= 6) {
        if (std::strcmp(argv[5], "360p") == 0) {
            resolution = VideoResolution::RES_360P;
        } else if (std::strcmp(argv[5], "180p") == 0) {
            resolution = VideoResolution::RES_180P;
        } else if (std::strcmp(argv[5], "720p") != 0) {
            std::cerr << "Error: Resolution must be '720p', '360p', or '180p'" << std::endl;
            return 1;
        }
    }

    // 设置信号处理
    std::signal(SIGINT, SignalHandler);
    std::signal(SIGTERM, SignalHandler);

    // 创建视频流发送器
    VideoStreamer streamer;

    // 初始化
    if (!streamer.Initialize(network_interface, server_ip, server_port, mode, resolution)) {
        std::cerr << "Failed to initialize video streamer" << std::endl;
        return 1;
    }

    // 启动
    if (!streamer.Start()) {
        std::cerr << "Failed to start video streamer" << std::endl;
        return 1;
    }

    std::cout << "Video streamer is running. Press Ctrl+C to stop." << std::endl;

    // 主循环：打印统计信息
    while (g_running) {
        std::this_thread::sleep_for(std::chrono::seconds(10));
        if (g_running) {
            streamer.PrintStats();
        }
    }

    // 停止
    streamer.Stop();
    streamer.PrintStats();

    std::cout << "Video streamer stopped." << std::endl;
    return 0;
}
