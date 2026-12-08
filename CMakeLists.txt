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

# RKNN runtime (NPU) không có file .pc → tìm thẳng thư viện + header trong RK_PREFIX
find_library(RKNN_LIB rknnrt PATHS ${RK_PREFIX}/lib/rknn ${RK_PREFIX}/lib NO_DEFAULT_PATH REQUIRED)
find_path(RKNN_INCLUDE rknn_api.h PATHS ${RK_PREFIX}/include NO_DEFAULT_PATH REQUIRED)

# Thư viện module camera
add_library(camera STATIC
    src/camera/camera_config.cpp
    src/camera/rtsp_source.cpp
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
    src/image/nv12_painter.cpp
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

# Thư viện mã hóa + phát: H.264 bằng MPP, đẩy lên RTSP server bằng GStreamer
add_library(encode STATIC
    src/encode/mpp_encoder.cpp
    src/encode/rtsp_publisher.cpp
)
target_include_directories(encode PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(encode PUBLIC camera PkgConfig::MPP PkgConfig::GST)
target_compile_options(encode PRIVATE -Wall -Wextra)

# Thư viện nhận diện: Detector (giao diện chung) + RknnModel (NPU) + từng loại model
add_library(detect STATIC
    src/detect/rknn_model.cpp
    src/detect/postprocess.cpp
    src/detect/detector_factory.cpp
    src/detect/yolov5_detector.cpp
)
target_include_directories(detect PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include ${RKNN_INCLUDE})
target_link_libraries(detect PUBLIC camera image ${RKNN_LIB})
target_compile_options(detect PRIVATE -Wall -Wextra)

# Thư viện ghép các bước: hàng đợi + luồng giải mã riêng cho mỗi camera
add_library(pipeline STATIC
    src/pipeline/decode_worker.cpp
    src/pipeline/detect_worker.cpp
    src/pipeline/stream_output.cpp
    src/pipeline/camera_pipeline.cpp
)
target_include_directories(pipeline PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(pipeline PUBLIC camera decode image display detect encode Threads::Threads)
target_compile_options(pipeline PRIVATE -Wall -Wextra)

# Thư viện quản lý: bật / tắt / sửa camera lúc đang chạy + giao diện web (cpp-httplib)
add_library(app STATIC
    src/app/camera_manager.cpp
    src/app/web_server.cpp
)
target_include_directories(app PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_include_directories(app SYSTEM PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/third_party)
target_link_libraries(app PUBLIC camera detect pipeline Threads::Threads)
target_compile_options(app PRIVATE -Wall -Wextra)

# Chương trình chính
add_executable(cam_manager src/main.cpp)
target_link_libraries(cam_manager PRIVATE camera decode image display detect encode pipeline app)
target_compile_definitions(cam_manager PRIVATE
    DEFAULT_CONFIG_PATH="${CMAKE_CURRENT_SOURCE_DIR}/config/cameras.yaml"
    WEB_DIR="${CMAKE_CURRENT_SOURCE_DIR}/web"
    MODELS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/models")
target_compile_options(cam_manager PRIVATE -Wall -Wextra)

# add_executable(fail_test tools/fail_test.cpp)
# target_link_libraries(fail_test PRIVATE yaml-cpp)
# Công cụ: chạy 1 model trên 1 ảnh NV12 (kiểm tra model không cần camera)
add_executable(detect_image tools/detect_image.cpp)
target_link_libraries(detect_image PRIVATE camera image detect)
target_compile_options(detect_image PRIVATE -Wall -Wextra)
