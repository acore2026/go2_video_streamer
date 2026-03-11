cmake_minimum_required(VERSION 3.10)
project(go2_video_streamer VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 14)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# 查找依赖包
find_package(Threads REQUIRED)

# 检测架构
if(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
    set(ARCH_DIR "aarch64")
else()
    set(ARCH_DIR "x86_64")
endif()

message(STATUS "Architecture: ${CMAKE_SYSTEM_PROCESSOR}, using ${ARCH_DIR} libraries")

# ==========================================
# 查找宇树 SDK
# ==========================================

# 方法1: 检查系统安装路径
if(EXISTS "/opt/unitree_robotics/lib/libunitree_sdk2.so" OR
   EXISTS "/opt/unitree_robotics/lib/libunitree_sdk2.a")
    set(UNITREE_SDK2_ROOT "/opt/unitree_robotics")
    message(STATUS "Found Unitree SDK2 in system path: ${UNITREE_SDK2_ROOT}")

# 方法2: 使用相对于项目的路径（SDK在同级目录的unitree_sdk中）
elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../unitree_sdk/unitree_sdk2-main/lib/${ARCH_DIR}/libunitree_sdk2.a")
    set(UNITREE_SDK2_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../unitree_sdk/unitree_sdk2-main")
    message(STATUS "Found Unitree SDK2 in sibling directory: ${UNITREE_SDK2_ROOT}")

# 方法3: 用户通过命令行指定
elseif(DEFINED ENV{UNITREE_SDK2_PATH})
    set(UNITREE_SDK2_ROOT "$ENV{UNITREE_SDK2_PATH}")
    message(STATUS "Using Unitree SDK2 from environment variable: ${UNITREE_SDK2_ROOT}")

# 方法4: 手动指定（缓存变量）
else()
    set(UNITREE_SDK2_ROOT "" CACHE PATH "Path to Unitree SDK2 (e.g., /home/unitree/unitree_sdk2-main or /opt/unitree_robotics)")

    if(NOT UNITREE_SDK2_ROOT OR NOT EXISTS "${UNITREE_SDK2_ROOT}")
        message(FATAL_ERROR
            "\n"
            "=====================================================================\n"
            "Cannot find Unitree SDK2. Please specify the SDK path using one of:\n"
            "\n"
            "1. Install SDK to system (recommended):\n"
            "   cd /path/to/unitree_sdk2-main && mkdir build && cd build\n"
            "   cmake .. && sudo make install\n"
            "\n"
            "2. Place SDK in sibling directory:\n"
            "   your_project/go2_video_streamer/\n"
            "   your_project/unitree_sdk/unitree_sdk2-main/\n"
            "\n"
            "3. Set environment variable:\n"
            "   export UNITREE_SDK2_PATH=/path/to/unitree_sdk2-main\n"
            "   cmake ..\n"
            "\n"
            "4. Pass path to cmake:\n"
            "   cmake .. -DUNITREE_SDK2_ROOT=/path/to/unitree_sdk2-main\n"
            "=====================================================================\n"
        )
    endif()
endif()

# 验证库文件存在
if(EXISTS "${UNITREE_SDK2_ROOT}/lib/${ARCH_DIR}/libunitree_sdk2.a")
    set(UNITREE_SDK2_LIB "${UNITREE_SDK2_ROOT}/lib/${ARCH_DIR}/libunitree_sdk2.a")
elseif(EXISTS "${UNITREE_SDK2_ROOT}/lib/libunitree_sdk2.a")
    set(UNITREE_SDK2_LIB "${UNITREE_SDK2_ROOT}/lib/libunitree_sdk2.a")
elseif(EXISTS "${UNITREE_SDK2_ROOT}/lib/libunitree_sdk2.so")
    set(UNITREE_SDK2_LIB "${UNITREE_SDK2_ROOT}/lib/libunitree_sdk2.so")
else()
    message(FATAL_ERROR "Cannot find libunitree_sdk2.a or libunitree_sdk2.so in ${UNITREE_SDK2_ROOT}/lib/")
endif()

message(STATUS "Unitree SDK2 library: ${UNITREE_SDK2_LIB}")

# 包含目录
include_directories(
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${UNITREE_SDK2_ROOT}/include
)

# 如果存在 thirdparty 目录，也加入
if(EXISTS "${UNITREE_SDK2_ROOT}/thirdparty/include")
    include_directories(${UNITREE_SDK2_ROOT}/thirdparty/include)
endif()

# ==========================================
# 查找 CycloneDDS 库
# ==========================================

# 方法1: 在 SDK 的 thirdparty 中查找
if(EXISTS "${UNITREE_SDK2_ROOT}/thirdparty/lib/${ARCH_DIR}")
    find_library(DDS_C_LIB
        NAMES ddsc
        PATHS ${UNITREE_SDK2_ROOT}/thirdparty/lib/${ARCH_DIR}
        NO_DEFAULT_PATH
    )
    find_library(DDS_CXX_LIB
        NAMES ddscxx
        PATHS ${UNITREE_SDK2_ROOT}/thirdparty/lib/${ARCH_DIR}
        NO_DEFAULT_PATH
    )
endif()

# 方法2: 在系统路径查找
if(NOT DDS_C_LIB)
    find_library(DDS_C_LIB NAMES ddsc)
endif()
if(NOT DDS_CXX_LIB)
    find_library(DDS_CXX_LIB NAMES ddscxx)
endif()

if(DDS_C_LIB)
    message(STATUS "Found DDS C library: ${DDS_C_LIB}")
endif()
if(DDS_CXX_LIB)
    message(STATUS "Found DDS C++ library: ${DDS_CXX_LIB}")
endif()

# ==========================================
# 构建目标
# ==========================================

set(SOURCES
    src/main.cpp
    src/video_streamer.cpp
)

add_executable(${PROJECT_NAME} ${SOURCES})

# 链接库
set(LINK_LIBRARIES
    ${UNITREE_SDK2_LIB}
    Threads::Threads
    dl
    rt
)

if(DDS_C_LIB)
    list(APPEND LINK_LIBRARIES ${DDS_C_LIB})
endif()
if(DDS_CXX_LIB)
    list(APPEND LINK_LIBRARIES ${DDS_CXX_LIB})
endif()

target_link_libraries(${PROJECT_NAME} ${LINK_LIBRARIES})

# 安装目标
install(TARGETS ${PROJECT_NAME}
    RUNTIME DESTINATION bin
)
