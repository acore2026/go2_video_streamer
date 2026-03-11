#!/usr/bin/env python3
"""
Go2 视频流接收服务端 (TCP 模式)

功能:
    - 接收来自 Go2 机器狗的 H264 视频流
    - 解码并显示视频
    - 支持保存视频到文件

依赖:
    pip install av numpy opencv-python

使用:
    python3 tcp_h264_server.py --port 8080 --display
    python3 tcp_h264_server.py --port 8080 --save output.mp4
"""

import socket
import struct
import threading
import argparse
import sys
import time
from datetime import datetime
from collections import deque

import av
import numpy as np

# 协议常量
TCP_MAGIC = b'GO2V'
HEADER_SIZE = 4 + 1 + 4 + 8  # 魔数 + 类型 + 长度 + 时间戳


class H264Decoder:
    """H264 解码器"""

    def __init__(self):
        self.codec = None
        self.codec_context = None
        self._init_decoder()
        self.frame_count = 0
        self.last_pts = 0

    def _init_decoder(self):
        """初始化解码器"""
        try:
            self.codec = av.CodecContext.create('h264', 'r')
            self.codec.thread_type = 'AUTO'
        except Exception as e:
            print(f"[Decoder] Failed to create decoder: {e}")
            raise

    def decode(self, h264_data: bytes) -> list:
        """解码 H264 数据，返回图像列表"""
        frames = []
        try:
            packets = self.codec.parse(h264_data)
            for packet in packets:
                try:
                    decoded_frames = self.codec.decode(packet)
                    for frame in decoded_frames:
                        self.frame_count += 1
                        # 转换为 numpy 数组
                        img = frame.to_ndarray(format='bgr24')
                        frames.append(img)
                except Exception as e:
                    print(f"[Decoder] Decode error: {e}")
        except Exception as e:
            print(f"[Decoder] Parse error: {e}")

        return frames

    def reset(self):
        """重置解码器（遇到错误时调用）"""
        print("[Decoder] Resetting decoder...")
        self._init_decoder()


class VideoStreamReceiver:
    """视频流接收器"""

    def __init__(self, port: int, display: bool = False, save_path: str = None):
        self.port = port
        self.display = display
        self.save_path = save_path

        self.socket = None
        self.client_socket = None
        self.running = False

        self.decoder = H264Decoder()
        self.video_writer = None

        # 统计
        self.bytes_received = 0
        self.frames_received = 0
        self.frames_decoded = 0
        self.start_time = None

        # 帧缓冲（用于平滑播放）
        self.frame_buffer = deque(maxlen=5)
        self.buffer_lock = threading.Lock()

    def start(self):
        """启动服务端"""
        self.running = True

        # 创建 socket
        self.socket = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.socket.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.socket.bind(('0.0.0.0', self.port))
        self.socket.listen(1)

        print(f"[Server] Listening on port {self.port}...")
        print(f"[Server] Display: {self.display}, Save: {self.save_path}")

        # 接受连接
        self.client_socket, client_addr = self.socket.accept()
        print(f"[Server] Client connected from {client_addr}")

        # 设置接收缓冲区
        self.client_socket.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 2 * 1024 * 1024)

        self.start_time = time.time()

        try:
            self._receive_loop()
        except Exception as e:
            print(f"[Server] Error: {e}")
        finally:
            self.stop()

    def _receive_loop(self):
        """主接收循环"""
        buffer = b''

        while self.running:
            try:
                # 读取数据
                data = self.client_socket.recv(65536)
                if not data:
                    print("[Server] Client disconnected")
                    break

                self.bytes_received += len(data)
                buffer += data

                # 处理缓冲区的完整帧
                while len(buffer) >= HEADER_SIZE:
                    # 查找魔数
                    magic_idx = buffer.find(TCP_MAGIC)
                    if magic_idx < 0:
                        # 魔数不存在，丢弃缓冲区
                        buffer = b''
                        break

                    if magic_idx > 0:
                        # 丢弃魔数前的数据
                        buffer = buffer[magic_idx:]

                    if len(buffer) < HEADER_SIZE:
                        # 数据不足，等待更多数据
                        break

                    # 解析头部
                    _, frame_type, data_len, timestamp = struct.unpack('>4sBII', buffer[:HEADER_SIZE])
                    data_len = socket.ntohl(data_len)
                    timestamp = socket.ntohl(timestamp >> 32) << 32 | socket.ntohl(timestamp & 0xFFFFFFFF)

                    # 检查数据长度合理性
                    if data_len > 10 * 1024 * 1024:  # 最大 10MB
                        print(f"[Server] Invalid frame size: {data_len}, dropping...")
                        buffer = buffer[4:]  # 丢弃魔数，继续查找
                        continue

                    if len(buffer) < HEADER_SIZE + data_len:
                        # 数据不足，等待更多数据
                        break

                    # 提取 H264 数据
                    h264_data = buffer[HEADER_SIZE:HEADER_SIZE + data_len]
                    buffer = buffer[HEADER_SIZE + data_len:]

                    self.frames_received += 1

                    # 解码并处理
                    self._process_frame(h264_data, frame_type)

            except socket.timeout:
                continue
            except Exception as e:
                print(f"[Server] Receive error: {e}")
                break

    def _process_frame(self, h264_data: bytes, frame_type: int):
        """处理解码后的帧"""
        # 解码
        frames = self.decoder.decode(h264_data)

        for img in frames:
            self.frames_decoded += 1

            # 添加 OSD 信息
            img = self._add_osd(img, frame_type)

            # 保存到文件
            if self.save_path and self.video_writer is None:
                self._init_video_writer(img.shape[1], img.shape[0])

            if self.video_writer:
                self.video_writer.write(img)

            # 显示
            if self.display:
                import cv2
                cv2.imshow('Go2 Video Stream', img)
                if cv2.waitKey(1) & 0xFF == ord('q'):
                    self.running = False
                    return

    def _add_osd(self, img: np.ndarray, frame_type: int) -> np.ndarray:
        """添加 OSD 信息"""
        import cv2

        h, w = img.shape[:2]
        resolution_str = {1: '720p', 2: '360p', 3: '180p'}.get(frame_type, 'unknown')

        # 计算统计信息
        elapsed = time.time() - self.start_time
        fps = self.frames_decoded / elapsed if elapsed > 0 else 0
        bitrate = (self.bytes_received * 8 / 1000000) / elapsed if elapsed > 0 else 0

        # 绘制信息
        lines = [
            f"Resolution: {resolution_str} ({w}x{h})",
            f"FPS: {fps:.1f}",
            f"Bitrate: {bitrate:.2f} Mbps",
            f"Frames: {self.frames_decoded}",
            f"Press 'q' to quit"
        ]

        y_offset = 30
        for line in lines:
            cv2.putText(img, line, (10, y_offset),
                       cv2.FONT_HERSHEY_SIMPLEX, 0.7, (0, 255, 0), 2)
            y_offset += 30

        return img

    def _init_video_writer(self, width: int, height: int):
        """初始化视频写入器"""
        import cv2

        fourcc = cv2.VideoWriter_fourcc(*'mp4v')
        self.video_writer = cv2.VideoWriter(self.save_path, fourcc, 30.0, (width, height))
        print(f"[Server] Saving video to {self.save_path}")

    def stop(self):
        """停止服务端"""
        print("\n[Server] Stopping...")
        self.running = False

        # 打印统计
        elapsed = time.time() - self.start_time if self.start_time else 0
        print(f"\n========== Server Stats ==========")
        print(f"  Runtime: {elapsed:.1f} s")
        print(f"  Bytes received: {self.bytes_received / 1024 / 1024:.2f} MB")
        print(f"  Frames received: {self.frames_received}")
        print(f"  Frames decoded: {self.frames_decoded}")
        print(f"  Average FPS: {self.frames_decoded / elapsed:.1f}" if elapsed > 0 else "  N/A")
        print(f"==================================\n")

        # 释放资源
        if self.video_writer:
            self.video_writer.release()
            print(f"[Server] Video saved to {self.save_path}")

        if self.display:
            import cv2
            cv2.destroyAllWindows()

        if self.client_socket:
            self.client_socket.close()
        if self.socket:
            self.socket.close()

        print("[Server] Stopped")


def main():
    parser = argparse.ArgumentParser(description='Go2 Video Stream Server')
    parser.add_argument('--port', type=int, default=8080, help='Server port (default: 8080)')
    parser.add_argument('--display', action='store_true', help='Display video')
    parser.add_argument('--save', type=str, help='Save video to file')

    args = parser.parse_args()

    if not args.display and not args.save:
        print("Warning: Neither --display nor --save specified. Only statistics will be shown.")
        print("Add --display to show video, or --save <file> to save to file.")

    receiver = VideoStreamReceiver(args.port, args.display, args.save)

    try:
        receiver.start()
    except KeyboardInterrupt:
        print("\nInterrupted by user")
    finally:
        receiver.stop()


if __name__ == '__main__':
    main()
