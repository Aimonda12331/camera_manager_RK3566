cmake_minimum_required(VERSION 3.16)
project(cam_manager LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0)
find_package(yaml-cpp REQUIRED)
find_package(Threads REQUIRED)

# MPP được build và cài ở ~/rockchip/prefix (không nằm trong thư mục hệ thống)
# → chỉ cho pkg-config biết chỗ tìm rockchip_mpp.pc
set(RK_PREFIX "$ENV{HOME}/rockchip/prefix" CACHE PATH "Thư mục cài MPP / RGA / RKNN")
set(ENV{PKG_CONFIG_PATH} "${RK_PREFIX}/lib/pkgconfig:$ENV{PKG_CONFIG_PATH}")
pkg_check_modules(MPP REQUIRED IMPORTED_TARGET rockchip_mpp)
pkg_check_modules(RGA REQUIRED IMPORTED_TARGET librga)

# Thư viện module camera
add_library(camera STATIC
    src/camera/camera_config.cpp
    src/camera/rtsp_source.cpp
    src/camera/frame_stats.cpp
)
target_include_directories(camera PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(camera PUBLIC PkgConfig::GST yaml-cpp Threads::Threads)
target_compile_options(camera PRIVATE -Wall -Wextra)

# Thư viện giải mã phần cứng (MPP), không phụ thuộc GStreamer
add_library(decode STATIC
    src/decode/mpp_decoder.cpp
)
target_include_directories(decode PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(decode PUBLIC PkgConfig::MPP Threads::Threads)
target_compile_options(decode PRIVATE -Wall -Wextra)

# Thư viện xử lý ảnh: dma-buf + resize/đổi màu bằng RGA, không phụ thuộc GStreamer/MPP
add_library(image STATIC
    src/image/dma_buffer.cpp
    src/image/rga_resizer.cpp
)
target_include_directories(image PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(image PUBLIC PkgConfig::RGA)
target_compile_options(image PRIVATE -Wall -Wextra)

# Thư viện hiển thị: cửa sổ xem trước qua X11 (GStreamer appsrc → ximagesink)
add_library(display STATIC
    src/display/x11_preview.cpp
)
target_include_directories(display PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(display PUBLIC PkgConfig::GST)
target_compile_options(display PRIVATE -Wall -Wextra)

# Thư viện ghép các bước: hàng đợi + luồng giải mã riêng cho mỗi camera
add_library(pipeline STATIC
    src/pipeline/decode_worker.cpp
)
target_include_directories(pipeline PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(pipeline PUBLIC camera decode Threads::Threads)
target_compile_options(pipeline PRIVATE -Wall -Wextra)

# Chương trình chính
add_executable(cam_manager src/main.cpp)
target_link_libraries(cam_manager PRIVATE camera decode image display pipeline)
target_compile_definitions(cam_manager PRIVATE
    DEFAULT_CONFIG_PATH="${CMAKE_CURRENT_SOURCE_DIR}/config/cameras.yaml")
target_compile_options(cam_manager PRIVATE -Wall -Wextra)

# add_executable(fail_test tools/fail_test.cpp)
# target_link_libraries(fail_test PRIVATE yaml-cpp)