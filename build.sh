#!/bin/bash

# Go2 Video Streamer 构建脚本

set -e

echo "Building Go2 Video Streamer..."

# 创建构建目录
mkdir -p build
cd build

# 配置和构建
cmake .. -DCMAKE_BUILD_TYPE=Release
make -j$(nproc)

echo ""
echo "Build completed successfully!"
echo "Binary location: $(pwd)/go2_video_streamer"
echo ""
echo "Usage example:"
echo "  sudo ./go2_video_streamer eth0 192.168.1.100 8080 tcp 720p"
