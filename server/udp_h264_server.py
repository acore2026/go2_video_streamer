#!/usr/bin/env python3
"""
Go2 视频流接收服务端 (UDP 模式)

功能:
    - 接收来自 Go2 机器狗的 H264 视频流 (UDP 分包)
    - 重组分包并解码显示

依赖:
    pip install av numpy opencv-python

使用:
    python3 udp_h264_server.py --port 8080 --display
"""

import socket
import struct
import argparse
import time
from collections import defaultdict, deque

import av
import numpy as np

# 协议常量
UDP_MAGIC = b'GV'
HEADER_SIZE = 2 + 2 + 8 + 2 + 2 + 1  # 魔数 + 序列号 + 时间戳 + 包序号 + 总包数 + 帧类型


class UDPFrameAssembler:
    """UDP 帧组装器"""

    def __init__(self, timeout_sec: float = 0.5):
        self.timeout_sec = timeout_sec
        # 存储正在组装的帧: sequence_num -> {timestamp, total_packets, packets_dict, last_update}
        self.pending_frames = {}
        self.completed_frames = deque(maxlen=10)

    def add_packet(self, data: bytes) -> bytes:
        """
        添加一个 UDP 包，返回组装完成的帧数据（如果完整）
        """
        if len(data) < HEADER_SIZE:
            return None

        # 解析头部
        magic = data[:2]
        if magic != UDP_MAGIC:
            return None

        offset = 2
        seq_num = struct.unpack('>H', data[offset:offset+2])[0]
        offset += 2

        timestamp = struct.unpack('>Q', data[offset:offset+8])[0]
        offset += 8

        packet_index = struct.unpack('>H', data[offset:offset+2])[0]
        offset += 2

        total_packets = struct.unpack('>H', data[offset:offset+2])[0]
        offset += 2

        frame_type = data[offset]
        offset += 1

        payload = data[offset:]

        # 初始化或获取帧
        if seq_num not in self.pending_frames:
            self.pending_frames[seq_num] = {
                'timestamp': timestamp,
                'frame_type': frame_type,
                'total_packets': total_packets,
                'packets': {},
                'last_update': time.time()
            }

        frame = self.pending_frames[seq_num]
        frame['packets'][packet_index] = payload
        frame['last_update'] = time.time()

        # 检查是否完整
        if len(frame['packets']) == total_packets:
            # 组装帧
            frame_data = bytearray()
            for i in range(total_packets):
                if i not in frame['packets']:
                    return None  # 不应该发生
                frame_data.extend(frame['packets'][i])

            # 移除已完成的帧
            del self.pending_frames[seq_num]

            return bytes(frame_data)

        # 清理超时帧
        self._cleanup_timeout_frames()

        return None

    def _cleanup_timeout_frames(self):
        """清理超时的未完成的帧"""
        now = time.time()
        expired = [seq for seq, frame in self.pending_frames.items()
                   if now - frame['last_update'] > self.timeout_sec]
        for seq in expired:
            del self.pending_frames[seq]


class H264Decoder:
    """H264 解码器"""

    def __init__(self):
        self.codec = None
        self._init_decoder()
        self.frame_count = 0

    def _init_decoder(self):
        """初始化解码器"""
        try:
            self.codec = av.CodecContext.create('h264', 'r')
            self.codec.thread_type = 'AUTO'
        except Exception as e:
            print(f"[Decoder] Failed to create decoder: {e}")
            raise

    def decode(self, h264_data: bytes) -> list:
        """解码 H264 数据"""
        frames = []
        try:
            packets = self.codec.parse(h264_data)
            for packet in packets:
                try:
                    decoded_frames = self.codec.decode(packet)
                    for frame in decoded_frames:
                        self.frame_count += 1
                        img = frame.to_ndarray(format='bgr24')
                        frames.append(img)
                except Exception as e:
                    pass  # 解码错误，继续
        except Exception as e:
            pass

        return frames

    def reset(self):
        """重置解码器"""
        self._init_decoder()


class UDPVideoReceiver:
    """UDP 视频流接收器"""

    def __init__(self, port: int, display: bool = False, save_path: str = None):
        self.port = port
        self.display = display
        self.save_path = save_path

        self.socket = None
        self.running = False

        self.assembler = UDPFrameAssembler()
        self.decoder = H264Decoder()
        self.video_writer = None

        # 统计
        self.packets_received = 0
        self.frames_completed = 0
        self.frames_decoded = 0
        self.bytes_received = 0
        self.start_time = None

    def start(self):
        """启动服务端"""
        self.running = True

        # 创建 UDP socket
        self.socket = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.socket.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.socket.bind(('0.0.0.0', self.port))

        # 设置接收缓冲区
        self.socket.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 8 * 1024 * 1024)

        print(f"[UDP Server] Listening on port {self.port}...")
        print(f"[UDP Server] Display: {self.display}, Save: {self.save_path}")

        self.start_time = time.time()

        try:
            self._receive_loop()
        except Exception as e:
            print(f"[UDP Server] Error: {e}")
        finally:
            self.stop()

    def _receive_loop(self):
        """主接收循环"""
        while self.running:
            try:
                data, addr = self.socket.recvfrom(2048)

                self.packets_received += 1
                self.bytes_received += len(data)

                # 组装帧
                frame_data = self.assembler.add_packet(data)

                if frame_data:
                    self.frames_completed += 1
                    self._process_frame(frame_data)

                # 打印统计
                if self.packets_received % 1000 == 0:
                    self._print_stats()

            except socket.timeout:
                continue
            except Exception as e:
                print(f"[UDP Server] Receive error: {e}")

    def _process_frame(self, h264_data: bytes):
        """处理解码后的帧"""
        frames = self.decoder.decode(h264_data)

        for img in frames:
            self.frames_decoded += 1

            # 添加 OSD
            img = self._add_osd(img)

            # 初始化视频写入器
            if self.save_path and self.video_writer is None:
                self._init_video_writer(img.shape[1], img.shape[0])

            if self.video_writer:
                self.video_writer.write(img)

            # 显示
            if self.display:
                import cv2
                cv2.imshow('Go2 UDP Video Stream', img)
                if cv2.waitKey(1) & 0xFF == ord('q'):
                    self.running = False
                    return

    def _add_osd(self, img: np.ndarray) -> np.ndarray:
        """添加 OSD 信息"""
        import cv2

        h, w = img.shape[:2]

        elapsed = time.time() - self.start_time
        fps = self.frames_decoded / elapsed if elapsed > 0 else 0
        bitrate = (self.bytes_received * 8 / 1000000) / elapsed if elapsed > 0 else 0

        lines = [
            f"UDP Mode - {w}x{h}",
            f"Packets: {self.packets_received}",
            f"Frames completed: {self.frames_completed}",
            f"FPS: {fps:.1f}",
            f"Bitrate: {bitrate:.2f} Mbps",
            f"Press 'q' to quit"
        ]

        y_offset = 30
        for line in lines:
            cv2.putText(img, line, (10, y_offset),
                       cv2.FONT_HERSHEY_SIMPLEX, 0.7, (0, 255, 255), 2)
            y_offset += 30

        return img

    def _init_video_writer(self, width: int, height: int):
        """初始化视频写入器"""
        import cv2

        fourcc = cv2.VideoWriter_fourcc(*'mp4v')
        self.video_writer = cv2.VideoWriter(self.save_path, fourcc, 30.0, (width, height))
        print(f"[UDP Server] Saving video to {self.save_path}")

    def _print_stats(self):
        """打印统计信息"""
        elapsed = time.time() - self.start_time
        if elapsed > 0:
            print(f"[Stats] Packets: {self.packets_received}, "
                  f"Frames: {self.frames_completed}/{self.frames_decoded}, "
                  f"FPS: {self.frames_decoded/elapsed:.1f}")

    def stop(self):
        """停止服务端"""
        print("\n[UDP Server] Stopping...")
        self.running = False

        elapsed = time.time() - self.start_time if self.start_time else 0
        print(f"\n========== UDP Server Stats ==========")
        print(f"  Runtime: {elapsed:.1f} s")
        print(f"  Packets received: {self.packets_received}")
        print(f"  Bytes received: {self.bytes_received / 1024 / 1024:.2f} MB")
        print(f"  Frames completed: {self.frames_completed}")
        print(f"  Frames decoded: {self.frames_decoded}")
        print(f"  Average FPS: {self.frames_decoded / elapsed:.1f}" if elapsed > 0 else "  N/A")
        print(f"=======================================\n")

        if self.video_writer:
            self.video_writer.release()
            print(f"[UDP Server] Video saved to {self.save_path}")

        if self.display:
            import cv2
            cv2.destroyAllWindows()

        if self.socket:
            self.socket.close()

        print("[UDP Server] Stopped")


def main():
    parser = argparse.ArgumentParser(description='Go2 UDP Video Stream Server')
    parser.add_argument('--port', type=int, default=8080, help='Server port (default: 8080)')
    parser.add_argument('--display', action='store_true', help='Display video')
    parser.add_argument('--save', type=str, help='Save video to file')

    args = parser.parse_args()

    if not args.display and not args.save:
        print("Warning: Neither --display nor --save specified. Add --display to show video.")

    receiver = UDPVideoReceiver(args.port, args.display, args.save)

    try:
        receiver.start()
    except KeyboardInterrupt:
        print("\nInterrupted by user")
    finally:
        receiver.stop()


if __name__ == '__main__':
    main()
