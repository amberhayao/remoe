cmake_minimum_required(VERSION 3.24)

if(POLICY CMP0144)
    cmake_policy(SET CMP0144 NEW)
    set(CMAKE_POLICY_DEFAULT_CMP0144 NEW)
endif()

project(remoe_host VERSION 0.1.3 LANGUAGES C CXX RC)

include(CTest)

if(NOT WIN32)
    message(FATAL_ERROR "remoe_host currently supports Windows only")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(LIBDATACHANNEL_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/libdatachannel-0.24.5"
    CACHE PATH "Path to libdatachannel source")
set(MBEDTLS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/mbedtls-3.6.7"
    CACHE PATH "Path to Mbed TLS source used by libdatachannel")

foreach(required_file
        "${LIBDATACHANNEL_ROOT}/CMakeLists.txt"
        "${LIBDATACHANNEL_ROOT}/include/rtc/rtc.hpp"
        "${LIBDATACHANNEL_ROOT}/deps/libjuice/CMakeLists.txt"
        "${LIBDATACHANNEL_ROOT}/deps/libsrtp/CMakeLists.txt"
        "${LIBDATACHANNEL_ROOT}/deps/plog/CMakeLists.txt"
        "${LIBDATACHANNEL_ROOT}/deps/usrsctp/CMakeLists.txt"
        "${MBEDTLS_ROOT}/CMakeLists.txt")
    if(NOT EXISTS "${required_file}")
        message(FATAL_ERROR "Missing libdatachannel dependency file: ${required_file}")
    endif()
endforeach()

# Build the cryptographic backend in-tree so developers do not need a separate
# OpenSSL SDK. Only the three Mbed TLS libraries required by libdatachannel are
# enabled; its command-line programs and tests remain out of the remoe build.
set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
set(USE_STATIC_MBEDTLS_LIBRARY ON CACHE BOOL "" FORCE)
set(USE_SHARED_MBEDTLS_LIBRARY OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(MBEDTLS_USER_CONFIG_FILE
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/remoe_mbedtls_user_config.h"
    CACHE FILEPATH "Mbed TLS features required by libdatachannel" FORCE)
add_subdirectory("${MBEDTLS_ROOT}" third_party/mbedtls EXCLUDE_FROM_ALL)

# libdatachannel and its bundled libSRTP use two generations of Mbed TLS CMake
# target/variable names. Provide both without modifying the vendored projects.
add_library(MbedTLS::MbedTLS ALIAS mbedtls)
add_library(MbedTLS::MbedX509 ALIAS mbedx509)
add_library(MbedTLS::MbedCrypto ALIAS mbedcrypto)
set(MbedTLS_INCLUDE_DIR "${MBEDTLS_ROOT}/include" CACHE PATH "" FORCE)
set(MbedTLS_LIBRARY mbedtls CACHE STRING "" FORCE)
set(MbedX509_LIBRARY mbedx509 CACHE STRING "" FORCE)
set(MbedCrypto_LIBRARY mbedcrypto CACHE STRING "" FORCE)
set(MBEDTLS_INCLUDE_DIRS "${MBEDTLS_ROOT}/include" CACHE PATH "" FORCE)
set(MBEDTLS_LIBRARY mbedtls CACHE STRING "" FORCE)
set(MBEDX509_LIBRARY mbedx509 CACHE STRING "" FORCE)
set(MBEDCRYPTO_LIBRARY mbedcrypto CACHE STRING "" FORCE)
set(MBEDTLS_LIBRARIES "mbedtls;mbedx509;mbedcrypto" CACHE STRING "" FORCE)
# Ensure libSRTP resolves its own compatibility FindMbedTLS module. The newer
# libdatachannel module attempts to mutate imported targets and is intended for
# installed Mbed TLS packages rather than add_subdirectory() targets.
list(PREPEND CMAKE_MODULE_PATH "${LIBDATACHANNEL_ROOT}/deps/libsrtp/cmake")

# Keep libdatachannel's shared-library configuration enabled so its vendored
# dependency install rules stay disabled, but link only its explicit static
# target below. Excluding the shared target from ALL prevents datachannel.dll
# from being built or copied into the application directory.
set(BUILD_SHARED_LIBS ON CACHE BOOL "Configure libdatachannel shared target" FORCE)
set(BUILD_SHARED_DEPS_LIBS OFF CACHE BOOL "" FORCE)
set(USE_MBEDTLS ON CACHE BOOL "" FORCE)
set(USE_GNUTLS OFF CACHE BOOL "" FORCE)
set(USE_NICE OFF CACHE BOOL "" FORCE)
set(PREFER_SYSTEM_LIB OFF CACHE BOOL "" FORCE)
set(NO_MEDIA OFF CACHE BOOL "" FORCE)
set(NO_WEBSOCKET OFF CACHE BOOL "" FORCE)
set(NO_EXAMPLES ON CACHE BOOL "" FORCE)
set(NO_TESTS ON CACHE BOOL "" FORCE)
set(LIBSRTP_TEST_APPS OFF CACHE BOOL "" FORCE)
set(LIBSRTP_INSTALL OFF CACHE BOOL "" FORCE)
set(ENABLE_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
add_subdirectory("${LIBDATACHANNEL_ROOT}" third_party/libdatachannel EXCLUDE_FROM_ALL)
set_target_properties(datachannel PROPERTIES EXCLUDE_FROM_ALL TRUE)

# Pinned Opus 1.5.2 source (BSD); static linkage, no extra runtime DLL.
set(BUILD_SHARED_LIBS OFF)
set(_remoe_build_testing ${BUILD_TESTING})
set(BUILD_TESTING OFF)
set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_SHARED_LIBRARY OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/opus-1.5.2 third_party/opus EXCLUDE_FROM_ALL)
set(BUILD_TESTING ${_remoe_build_testing})
add_library(remoe_audio STATIC src/opus_audio.cpp src/windows_audio.cpp)
target_include_directories(remoe_audio PUBLIC src)
target_compile_definitions(remoe_audio PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
target_compile_options(remoe_audio PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4 /EHsc /utf-8>)
target_link_libraries(remoe_audio PUBLIC Opus::opus PRIVATE ole32 uuid)
install(FILES third_party/opus-1.5.2/COPYING DESTINATION licenses/opus)

set(REMOE_WEBRTC_TRANSPORT_SOURCES
    src/direct_connection.cpp
    src/direct_connection.h
    src/tcp_server.cpp
    src/tcp_server.h
    src/webrtc_tcp_bootstrap.cpp
    src/webrtc_tcp_bootstrap.h
    src/webrtc_transport.cpp
    src/webrtc_transport.h
    src/weak_video.cpp
    src/weak_video.h
    src/webrtc_websocket_signaling.cpp
    src/webrtc_websocket_signaling.h)

function(add_remoe_webrtc_transport target enable_native_receiver)
    add_library(${target} STATIC ${REMOE_WEBRTC_TRANSPORT_SOURCES})
    target_include_directories(${target} PUBLIC src)
    target_compile_definitions(${target}
        PUBLIC REMOE_ENABLE_NATIVE_VIDEO_RECEIVER=${enable_native_receiver}
        PRIVATE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        _WIN32_WINNT=0x0A00)
    target_compile_options(${target} PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
    target_link_libraries(${target}
        PUBLIC LibDataChannel::LibDataChannelStatic bcrypt crypt32 winmm ws2_32
        PRIVATE mbedtls)
endfunction()

# The shipping Host only answers browser/Android offers and sends encoded video.
# Keep the experimental C++ receive path out of that binary.
add_remoe_webrtc_transport(remoe_webrtc_transport 0)

# The oneVPL dispatcher is shared by the host encoder and optional native client
# decoder. If the vendored source is absent, the host remains buildable with its
# NVENC fallback.
set(VPL_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/libvpl"
    CACHE PATH "Path to Intel oneVPL source")
option(REMOE_BUILD_CLIENT "Build the experimental Windows video client" OFF)
option(REMOE_BUILD_X264_HOST "Build the GPL GDI/libyuv/x264 host" OFF)
option(REMOE_BUILD_GDI_HOST "Build the GDI/NVENC hardware encoding host" OFF)

# Native-client and end-to-end transport tests still exercise the legacy C++
# receive path without adding it back to remoe_host.exe.
if(REMOE_BUILD_CLIENT OR BUILD_TESTING)
    add_remoe_webrtc_transport(remoe_webrtc_transport_with_receiver 1)
endif()

if(EXISTS "${VPL_ROOT}/api/vpl/mfxvideo.h")
    # Build only the dispatcher. This avoids oneVPL's standalone packaging CMake,
    # which does not support every multi-config generator used by this project.
    add_library(remoe_vpl_dispatcher STATIC
        "${VPL_ROOT}/libvpl/src/windows/main.cpp"
        "${VPL_ROOT}/libvpl/src/windows/mfx_critical_section.cpp"
        "${VPL_ROOT}/libvpl/src/windows/mfx_dispatcher.cpp"
        "${VPL_ROOT}/libvpl/src/windows/mfx_dispatcher_log.cpp"
        "${VPL_ROOT}/libvpl/src/windows/mfx_driver_store_loader.cpp"
        "${VPL_ROOT}/libvpl/src/windows/mfx_dxva2_device.cpp"
        "${VPL_ROOT}/libvpl/src/windows/mfx_function_table.cpp"
        "${VPL_ROOT}/libvpl/src/windows/mfx_library_iterator.cpp"
        "${VPL_ROOT}/libvpl/src/windows/mfx_load_dll.cpp"
        "${VPL_ROOT}/libvpl/src/windows/mfx_win_reg_key.cpp"
        "${VPL_ROOT}/libvpl/src/mfx_dispatcher_vpl.cpp"
        "${VPL_ROOT}/libvpl/src/mfx_dispatcher_vpl_loader.cpp"
        "${VPL_ROOT}/libvpl/src/mfx_dispatcher_vpl_config.cpp"
        "${VPL_ROOT}/libvpl/src/mfx_dispatcher_vpl_lowlatency.cpp"
        "${VPL_ROOT}/libvpl/src/mfx_dispatcher_vpl_log.cpp"
        "${VPL_ROOT}/libvpl/src/mfx_dispatcher_vpl_msdk.cpp"
        "${VPL_ROOT}/libvpl/src/mfx_config_interface/mfx_config_interface.cpp"
        "${VPL_ROOT}/libvpl/src/mfx_config_interface/mfx_config_interface_string_api.cpp")
    target_include_directories(remoe_vpl_dispatcher
        PUBLIC "${VPL_ROOT}/api"
        PRIVATE "${VPL_ROOT}/libvpl")
    target_compile_definitions(remoe_vpl_dispatcher PRIVATE
        MFX_DEPRECATED_OFF
        ONEVPL_EXPERIMENTAL)
endif()

set(NVENC_SDK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/NVENC_Video_Codec_SDK_13.0.37"
    CACHE PATH "Path to NVIDIA Video Codec SDK")
set(NVENC_INTERFACE_DIR "${NVENC_SDK_ROOT}/Interface")
set(NVENC_SAMPLE_DIR "${NVENC_SDK_ROOT}/Samples/NvCodec")

foreach(required_file
        "${NVENC_INTERFACE_DIR}/nvEncodeAPI.h"
        "${NVENC_SAMPLE_DIR}/NvEncoder/NvEncoder.h"
        "${NVENC_SAMPLE_DIR}/NvEncoder/NvEncoder.cpp"
        "${NVENC_SAMPLE_DIR}/NvEncoder/NvEncoderD3D11.cpp")
    if(NOT EXISTS "${required_file}")
        message(FATAL_ERROR "Missing NVENC SDK file: ${required_file}")
    endif()
endforeach()

add_library(remoe_physical_display STATIC src/physical_display.cpp)
target_include_directories(remoe_physical_display PUBLIC src)
target_compile_definitions(remoe_physical_display PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
target_compile_options(remoe_physical_display PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
target_link_libraries(remoe_physical_display PRIVATE user32 cfgmgr32 setupapi)

function(add_remoe_hardware_host target)
    add_executable(${target}
        src/text_input.cpp
        src/text_input.h
        src/remoe.rc
        src/remoe_host.manifest
        src/file_clipboard.cpp
        src/file_download.cpp
        src/clipboard.cpp
        src/clipboard.h
        src/clipboard_history.cpp
        src/host_clipboard_history.cpp
        src/host_identity.cpp
        src/host_identity.h
        src/main.cpp
        src/adaptive_stream_controller.cpp
        src/adaptive_stream_controller.h
        src/protocol.h
        src/video_encoder.h
        src/windows_service.cpp
        src/windows_service.h
        src/nvenc_api_loader.cpp
        src/nvenc_encoder.cpp
        "${NVENC_SAMPLE_DIR}/NvEncoder/NvEncoder.cpp"
        "${NVENC_SAMPLE_DIR}/NvEncoder/NvEncoderD3D11.cpp"
        ${ARGN})

    target_include_directories(${target} PRIVATE
        src
        "${NVENC_INTERFACE_DIR}"
        "${NVENC_SAMPLE_DIR}"
        "${NVENC_SDK_ROOT}/Samples/Utils")

    target_compile_definitions(${target} PRIVATE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        REMOE_VERSION="${PROJECT_VERSION}"
        _WIN32_WINNT=0x0A00)

    target_compile_options(${target} PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)

    target_link_options(${target} PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/MANIFESTUAC:NO>)

    target_link_libraries(${target} PRIVATE
        comdlg32
        remoe_webrtc_transport
        remoe_audio
        remoe_physical_display
        advapi32
        d3d11
        dxgi
        ole32
        oleaut32
        shell32
        userenv
        wtsapi32
        ws2_32)
    install(TARGETS ${target} RUNTIME DESTINATION bin)
endfunction()

add_remoe_hardware_host(remoe_host
    src/host_display_panel.cpp
    src/host_display_panel.h
    src/host_display_panel.rc
    src/confirmed_file_clipboard.cpp
    src/confirmed_file_inbox.cpp
    src/desktop_capture.cpp
    src/desktop_capture.h
    src/video_encoder.cpp)

if(TARGET remoe_vpl_dispatcher)
    target_sources(remoe_host PRIVATE src/vpl_encoder.cpp)
    target_compile_definitions(remoe_host PRIVATE
        REMOE_HAS_VPL_ENCODER=1
        ONEVPL_EXPERIMENTAL)
    target_link_libraries(remoe_host PRIVATE remoe_vpl_dispatcher)
else()
    message(WARNING "Intel oneVPL source not found at ${VPL_ROOT}; remoe_host will use NVENC only")
endif()

if(REMOE_BUILD_GDI_HOST)
    add_remoe_hardware_host(remoe_host_gdi
        src/gdi_capture.cpp
        src/gdi_capture.h
        src/cpu_av1_encoder.cpp
        src/cpu_av1_encoder.h)
    target_compile_definitions(remoe_host_gdi PRIVATE REMOE_GDI_HARDWARE_HOST=1)
    target_link_libraries(remoe_host_gdi PRIVATE gdi32 user32)
endif()

# Standalone AV1 recorder; FFmpeg is needed only for MP4 remux.
add_executable(remoe_recorder WIN32 src/recorder_main.cpp src/desktop_capture.cpp src/remoe.rc
    src/video_encoder.cpp src/nvenc_encoder.cpp src/nvenc_api_loader.cpp
    "${NVENC_SAMPLE_DIR}/NvEncoder/NvEncoder.cpp"
    "${NVENC_SAMPLE_DIR}/NvEncoder/NvEncoderD3D11.cpp")
target_include_directories(remoe_recorder PRIVATE src "${NVENC_INTERFACE_DIR}"
    "${NVENC_SAMPLE_DIR}" "${NVENC_SDK_ROOT}/Samples/Utils")
if(TARGET remoe_vpl_dispatcher)
    target_sources(remoe_recorder PRIVATE src/vpl_encoder.cpp)
    target_compile_definitions(remoe_recorder PRIVATE REMOE_HAS_VPL_ENCODER=1 ONEVPL_EXPERIMENTAL)
    target_link_libraries(remoe_recorder PRIVATE remoe_vpl_dispatcher)
endif()
target_compile_definitions(remoe_recorder PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
target_compile_options(remoe_recorder PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
target_link_libraries(remoe_recorder PRIVATE remoe_physical_display d3d11 dwmapi dxgi ole32 shell32 user32 gdi32 winmm)
install(TARGETS remoe_recorder RUNTIME DESTINATION bin)

if(REMOE_BUILD_X264_HOST)
    set(LIBYUV_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/libyuv"
        CACHE PATH "Path to libyuv source")
    set(X264_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/x264"
        CACHE PATH "Path to x264 source")
    set(X264_BUILD_ROOT "${X264_ROOT}/build-msvc"
        CACHE PATH "Path to configured x264 MSVC build")
    set(X264_LIBRARY "${X264_BUILD_ROOT}/libx264.lib"
        CACHE FILEPATH "Path to the static x264 library")

    foreach(required_file
            "${LIBYUV_ROOT}/CMakeLists.txt"
            "${LIBYUV_ROOT}/include/libyuv.h"
            "${X264_ROOT}/x264.h"
            "${X264_BUILD_ROOT}/x264_config.h"
            "${X264_LIBRARY}")
        if(NOT EXISTS "${required_file}")
            message(FATAL_ERROR
                "Missing x264 host dependency file: ${required_file}. "
                "See README.md for the separate GPL build instructions.")
        endif()
    endforeach()

    set(UNIT_TEST OFF CACHE BOOL "Build libyuv unit tests" FORCE)
    set(CMAKE_DISABLE_FIND_PACKAGE_JPEG TRUE CACHE BOOL
        "The remoe x264 path does not use libyuv MJPEG conversion" FORCE)
    add_subdirectory("${LIBYUV_ROOT}" third_party/libyuv EXCLUDE_FROM_ALL)

    add_library(remoe_x264 STATIC IMPORTED GLOBAL)
    set_target_properties(remoe_x264 PROPERTIES
        IMPORTED_LOCATION "${X264_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${X264_ROOT};${X264_BUILD_ROOT}")

    add_executable(remoe_host_x264
        src/text_input.cpp
        src/text_input.h
        src/remoe.rc
        src/remoe_host.manifest
        src/file_clipboard.cpp
        src/file_download.cpp
        src/clipboard.cpp
        src/clipboard.h
        src/clipboard_history.cpp
        src/host_clipboard_history.cpp
        src/encoded_video_frame.h
        src/gdi_capture.cpp
        src/gdi_capture.h
        src/host_identity.cpp
        src/host_identity.h
        src/main.cpp
        src/adaptive_stream_controller.cpp
        src/adaptive_stream_controller.h
        src/protocol.h
        src/windows_service.cpp
        src/windows_service.h
        src/x264_encoder.cpp
        src/x264_encoder.h)
    target_include_directories(remoe_host_x264 PRIVATE
        src
        "${LIBYUV_ROOT}/include")
    target_compile_definitions(remoe_host_x264 PRIVATE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        REMOE_VERSION="${PROJECT_VERSION}"
        REMOE_X264_HOST=1
        _WIN32_WINNT=0x0A00)
    target_compile_options(remoe_host_x264 PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
    target_link_options(remoe_host_x264 PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/MANIFESTUAC:NO>)
    target_link_libraries(remoe_host_x264 PRIVATE
        comdlg32
        remoe_webrtc_transport
        remoe_audio
        remoe_physical_display
        yuv
        remoe_x264
        advapi32
        gdi32
        ole32
        oleaut32
        shell32
        user32
        userenv
        wtsapi32
        ws2_32)
    install(TARGETS remoe_host_x264 RUNTIME DESTINATION bin)
    install(FILES "${X264_ROOT}/COPYING" DESTINATION licenses/x264)
    install(FILES "${LIBYUV_ROOT}/LICENSE" DESTINATION licenses/libyuv)
endif()

if(REMOE_BUILD_CLIENT AND TARGET remoe_vpl_dispatcher)
    add_executable(remoe_client WIN32
        src/remoe.rc
        src/account_client.cpp
        src/account_client.h
        src/file_clipboard.cpp
        src/file_download.cpp
        src/clipboard.cpp
        src/clipboard.h
        src/client_identity.cpp
        src/client_identity.h
        src/client_main.cpp
        src/client_options.cpp
        src/client_options.h
        src/frame_age.h
        src/http_client.cpp
        src/http_client.h
        src/launcher_window.cpp
        src/launcher_window.h
        src/mf_decoder.cpp
        src/nv_decoder.cpp
        src/video_preferences.cpp
        src/video_preferences.h
        src/video_preferences_controls.cpp
        src/video_preferences_controls.h
        src/protocol.h
        src/remoe_client.manifest
        src/video_chunk_assembler.h
        src/video_decoder.cpp
        src/video_decoder.h
        src/video_delay_load.h
        src/video_upload.cpp
        src/video_upload.h
        src/video_yuv420.h
        src/video_window.cpp
        src/video_window.h
        src/vpl_decoder.cpp
        src/vpl_decoder.h)

    target_include_directories(remoe_client PRIVATE src)
    target_compile_definitions(remoe_client PRIVATE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        UNICODE
        _UNICODE
        _WIN32_WINNT=0x0A00)
    target_compile_options(remoe_client PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
    if(MSVC)
        target_link_options(remoe_client PRIVATE "/DELAYLOAD:MFPlat.DLL")
        target_link_libraries(remoe_client PRIVATE delayimp)
    endif()

    option(REMOE_BUILD_NVDEC "Enable optional NVIDIA decoding in the Windows client" ON)
    if(REMOE_BUILD_NVDEC AND MSVC AND CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64")
        find_path(REMOE_NVDEC_CUDA_INCLUDE cuda.h HINTS ENV CUDA_PATH PATH_SUFFIXES include)
        find_library(REMOE_NVDEC_CUDA_LIBRARY NAMES cuda HINTS ENV CUDA_PATH
            PATH_SUFFIXES lib/x64)
        set(_nvcuvid_library "${NVENC_SDK_ROOT}/Lib/win/x64/nvcuvid.lib")
        if(EXISTS "${REMOE_NVDEC_CUDA_INCLUDE}/cuda.h"
                AND EXISTS "${REMOE_NVDEC_CUDA_LIBRARY}"
                AND EXISTS "${_nvcuvid_library}"
                AND EXISTS "${NVENC_INTERFACE_DIR}/nvcuvid.h"
                AND EXISTS "${NVENC_SAMPLE_DIR}/NvDecoder/NvDecoder.h"
                AND EXISTS "${NVENC_SAMPLE_DIR}/NvDecoder/NvDecoder.cpp")
            target_sources(remoe_client PRIVATE "${NVENC_SAMPLE_DIR}/NvDecoder/NvDecoder.cpp")
            target_include_directories(remoe_client PRIVATE "${REMOE_NVDEC_CUDA_INCLUDE}"
                "${NVENC_INTERFACE_DIR}" "${NVENC_SAMPLE_DIR}" "${NVENC_SDK_ROOT}/Samples/Utils")
            target_compile_definitions(remoe_client PRIVATE REMOE_HAS_NVDEC=1)
            target_link_libraries(remoe_client PRIVATE "${REMOE_NVDEC_CUDA_LIBRARY}" "${_nvcuvid_library}")
            target_link_options(remoe_client PRIVATE "/DELAYLOAD:nvcuda.dll" "/DELAYLOAD:nvcuvid.dll")
        else()
            message(STATUS "CUDA or NVDEC SDK not found; remoe_client will use Media Foundation or oneVPL")
        endif()
    endif()

    target_link_libraries(remoe_client PRIVATE
        comdlg32
        remoe_webrtc_transport_with_receiver
        remoe_audio
        remoe_vpl_dispatcher
        d3d11
        dxgi
        imm32
        mfplat
        mfuuid
        advapi32
        wtsapi32
        shell32
        ole32
        winhttp)
    install(TARGETS remoe_client RUNTIME DESTINATION bin)
elseif(REMOE_BUILD_CLIENT)
    message(STATUS "Intel oneVPL source not found at ${VPL_ROOT}; skipping remoe_client")
endif()

if(BUILD_TESTING)
    add_executable(remoe_video_yuv420_test tests/video_yuv420_test.cpp)
    target_include_directories(remoe_video_yuv420_test PRIVATE src)
    add_test(NAME video_yuv420 COMMAND remoe_video_yuv420_test)

    add_executable(remoe_recorder_options_test tests/recorder_options_test.cpp)
    target_include_directories(remoe_recorder_options_test PRIVATE src)
    target_compile_options(remoe_recorder_options_test PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
    add_test(NAME recorder_options COMMAND remoe_recorder_options_test)

    add_executable(remoe_client_video_mode_test tests/client_video_mode_test.cpp src/client_options.cpp)
    target_compile_definitions(remoe_client_video_mode_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
    target_compile_options(remoe_client_video_mode_test PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
    target_link_libraries(remoe_client_video_mode_test PRIVATE
        remoe_audio remoe_webrtc_transport_with_receiver LibJuice::LibJuiceStatic)
    add_test(NAME client_video_mode COMMAND remoe_client_video_mode_test)
    set_tests_properties(client_video_mode PROPERTIES TIMEOUT 65)

    add_executable(remoe_windows_audio_smoke tests/windows_audio_smoke.cpp)
    target_link_libraries(remoe_windows_audio_smoke PRIVATE remoe_audio ole32 uuid)
    target_compile_definitions(remoe_windows_audio_smoke PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    add_test(NAME windows_audio_smoke COMMAND remoe_windows_audio_smoke)
    set_tests_properties(windows_audio_smoke PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 15 LABELS hardware RUN_SERIAL TRUE)
    add_executable(remoe_opus_audio_test tests/opus_audio_test.cpp)
    target_link_libraries(remoe_opus_audio_test PRIVATE remoe_audio)
    add_test(NAME opus_audio COMMAND remoe_opus_audio_test)
    add_executable(remoe_opus_transport_test tests/opus_transport_test.cpp)
    target_link_libraries(remoe_opus_transport_test PRIVATE remoe_audio remoe_webrtc_transport_with_receiver)
    target_compile_definitions(remoe_opus_transport_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    add_test(NAME opus_transport COMMAND remoe_opus_transport_test)
    set_tests_properties(opus_transport PROPERTIES TIMEOUT 35)
    add_executable(remoe_opus_optional_track_test tests/opus_optional_track_test.cpp)
    target_link_libraries(remoe_opus_optional_track_test PRIVATE remoe_audio remoe_webrtc_transport_with_receiver)
    add_test(NAME opus_optional_track COMMAND remoe_opus_optional_track_test)
    set_tests_properties(opus_optional_track PROPERTIES TIMEOUT 45)
    add_executable(remoe_file_clipboard_transport_test tests/file_clipboard_transport_test.cpp src/file_clipboard.cpp src/file_download.cpp)
    target_include_directories(remoe_file_clipboard_transport_test PRIVATE src)
    target_compile_definitions(remoe_file_clipboard_transport_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_compile_options(remoe_file_clipboard_transport_test PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4 /EHsc /utf-8>)
    target_link_libraries(remoe_file_clipboard_transport_test PRIVATE remoe_webrtc_transport shell32 user32 advapi32 wtsapi32 ole32)
    add_test(NAME file_clipboard_transport COMMAND remoe_file_clipboard_transport_test)
    set_tests_properties(file_clipboard_transport PROPERTIES TIMEOUT 100 LABELS performance)
    add_executable(remoe_file_clipboard_test tests/file_clipboard_test.cpp src/file_clipboard.cpp src/file_download.cpp)
    target_include_directories(remoe_file_clipboard_test PRIVATE src)
    target_compile_definitions(remoe_file_clipboard_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_compile_options(remoe_file_clipboard_test PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4 /EHsc /utf-8>)
    target_link_libraries(remoe_file_clipboard_test PRIVATE shell32 user32 advapi32 wtsapi32 ole32)
    add_test(NAME file_clipboard_win32 COMMAND remoe_file_clipboard_test --clipboard)
    set_tests_properties(file_clipboard_win32 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 20)
    add_test(NAME file_clipboard COMMAND remoe_file_clipboard_test)

    add_executable(remoe_confirmed_file_clipboard_test
        tests/confirmed_file_clipboard_test.cpp src/file_clipboard.cpp)
    target_include_directories(remoe_confirmed_file_clipboard_test PRIVATE src)
    target_compile_definitions(remoe_confirmed_file_clipboard_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_compile_options(remoe_confirmed_file_clipboard_test PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4 /EHsc /utf-8>)
    target_link_libraries(remoe_confirmed_file_clipboard_test PRIVATE shell32 user32 advapi32 wtsapi32)
    add_test(NAME confirmed_file_clipboard COMMAND remoe_confirmed_file_clipboard_test)

    add_executable(remoe_clipboard_privacy_test tests/clipboard_privacy_test.cpp)
    target_include_directories(remoe_clipboard_privacy_test PRIVATE src)
    add_test(NAME clipboard_privacy COMMAND remoe_clipboard_privacy_test)
    add_executable(remoe_clipboard_history_test tests/clipboard_history_test.cpp src/clipboard_history.cpp)
    target_include_directories(remoe_clipboard_history_test PRIVATE src)
    target_compile_options(remoe_clipboard_history_test PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4 /EHsc /utf-8>)
    add_test(NAME clipboard_history COMMAND remoe_clipboard_history_test)
    add_executable(remoe_stdio_log_test tests/stdio_log_test.cpp)
    target_include_directories(remoe_stdio_log_test PRIVATE src)
    target_compile_definitions(remoe_stdio_log_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_compile_options(remoe_stdio_log_test PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
    add_test(NAME stdio_log COMMAND remoe_stdio_log_test)
    set_tests_properties(stdio_log PROPERTIES TIMEOUT 25)

    add_executable(remoe_desktop_capture_recovery_smoke
        tests/desktop_capture_recovery_smoke.cpp src/desktop_capture.cpp)
    target_include_directories(remoe_desktop_capture_recovery_smoke PRIVATE src)
    target_compile_definitions(remoe_desktop_capture_recovery_smoke PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_compile_options(remoe_desktop_capture_recovery_smoke PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
    target_link_libraries(remoe_desktop_capture_recovery_smoke PRIVATE remoe_physical_display d3d11 dxgi user32)
    add_test(NAME desktop_capture_recovery COMMAND remoe_desktop_capture_recovery_smoke)
    set_tests_properties(desktop_capture_recovery PROPERTIES TIMEOUT 20 SKIP_RETURN_CODE 77 LABELS hardware)

    add_executable(remoe_capture_failure_contract_test tests/capture_failure_contract_test.cpp)
    target_include_directories(remoe_capture_failure_contract_test PRIVATE src)
    target_compile_definitions(remoe_capture_failure_contract_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_compile_options(remoe_capture_failure_contract_test PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
    add_test(NAME capture_failure_contract COMMAND remoe_capture_failure_contract_test)

    add_executable(remoe_session_display_test tests/session_display_test.cpp)
    target_include_directories(remoe_session_display_test PRIVATE src)
    add_test(NAME session_display COMMAND remoe_session_display_test)

    add_executable(remoe_physical_display_test tests/physical_display_test.cpp)
    target_compile_definitions(remoe_physical_display_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_compile_options(remoe_physical_display_test PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
    target_link_libraries(remoe_physical_display_test PRIVATE remoe_physical_display)
    add_test(NAME physical_display COMMAND remoe_physical_display_test)

    add_executable(remoe_host_recovery_test tests/host_recovery_test.cpp)
    target_include_directories(remoe_host_recovery_test PRIVATE src)
    target_compile_options(remoe_host_recovery_test PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
    add_test(NAME host_recovery COMMAND remoe_host_recovery_test)

    add_executable(remoe_encoder_recovery_test tests/encoder_recovery_test.cpp)
    target_include_directories(remoe_encoder_recovery_test PRIVATE src)
    target_compile_options(remoe_encoder_recovery_test PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
    add_test(NAME encoder_recovery COMMAND remoe_encoder_recovery_test)

    add_executable(remoe_input_desktop_thread_test tests/input_desktop_thread_test.cpp)
    target_include_directories(remoe_input_desktop_thread_test PRIVATE src)
    target_compile_definitions(remoe_input_desktop_thread_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_compile_options(remoe_input_desktop_thread_test PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
    target_link_libraries(remoe_input_desktop_thread_test PRIVATE user32)
    add_test(NAME input_desktop_thread COMMAND remoe_input_desktop_thread_test)
    set_tests_properties(input_desktop_thread PROPERTIES TIMEOUT 20)

    add_executable(remoe_text_input_test tests/text_input_test.cpp src/text_input.cpp)
    target_include_directories(remoe_text_input_test PRIVATE src)
    target_compile_definitions(remoe_text_input_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_compile_options(remoe_text_input_test PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
    target_link_libraries(remoe_text_input_test PRIVATE user32)
    add_test(NAME text_input COMMAND remoe_text_input_test)

    add_executable(remoe_frame_age_test
        tests/frame_age_test.cpp)
    target_include_directories(remoe_frame_age_test PRIVATE src)
    target_compile_options(remoe_frame_age_test PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
    add_test(NAME frame_age COMMAND remoe_frame_age_test)

    add_executable(remoe_video_chunk_assembler_test
        tests/video_chunk_assembler_test.cpp)
    target_include_directories(remoe_video_chunk_assembler_test PRIVATE src)
    target_compile_options(remoe_video_chunk_assembler_test PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
    add_test(NAME video_chunk_assembler COMMAND remoe_video_chunk_assembler_test)

    add_executable(remoe_adaptive_stream_controller_test
        tests/adaptive_stream_controller_test.cpp
        src/adaptive_stream_controller.cpp
        src/adaptive_stream_controller.h)
    target_include_directories(remoe_adaptive_stream_controller_test PRIVATE src)
    target_compile_options(remoe_adaptive_stream_controller_test PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
    add_test(NAME adaptive_stream_controller COMMAND remoe_adaptive_stream_controller_test)

    add_executable(remoe_av1_rtp_recovery_test tests/av1_rtp_recovery_test.cpp)
    target_link_libraries(remoe_av1_rtp_recovery_test PRIVATE remoe_webrtc_transport_with_receiver)
    add_test(NAME av1_rtp_recovery COMMAND remoe_av1_rtp_recovery_test)

    add_executable(remoe_weak_video_test tests/weak_video_test.cpp)
    target_link_libraries(remoe_weak_video_test PRIVATE remoe_webrtc_transport_with_receiver)
    add_test(NAME weak_video COMMAND remoe_weak_video_test)
    set_tests_properties(weak_video PROPERTIES TIMEOUT 15)

    if(REMOE_BUILD_X264_HOST)
        add_executable(remoe_x264_encoder_smoke
            tests/x264_encoder_smoke.cpp
            src/x264_encoder.cpp
            src/x264_encoder.h
            src/encoded_video_frame.h)
        target_include_directories(remoe_x264_encoder_smoke PRIVATE
            src
            "${LIBYUV_ROOT}/include")
        target_compile_options(remoe_x264_encoder_smoke PRIVATE
            $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
        target_link_libraries(remoe_x264_encoder_smoke PRIVATE yuv remoe_x264)
        add_test(NAME x264_encoder_smoke COMMAND remoe_x264_encoder_smoke)
        set_tests_properties(x264_encoder_smoke PROPERTIES TIMEOUT 30)
    endif()

    add_executable(remoe_video_recovery_transport_test tests/video_recovery_transport_test.cpp)
    target_include_directories(remoe_video_recovery_transport_test PRIVATE src)
    target_compile_definitions(remoe_video_recovery_transport_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
    target_link_libraries(remoe_video_recovery_transport_test PRIVATE remoe_webrtc_transport_with_receiver)
    add_test(NAME video_recovery_transport COMMAND remoe_video_recovery_transport_test)
    set_tests_properties(video_recovery_transport PROPERTIES TIMEOUT 25)

    add_executable(remoe_video_recovery_watchdog_test tests/video_recovery_watchdog_test.cpp)
    target_include_directories(remoe_video_recovery_watchdog_test PRIVATE src)
    add_test(NAME video_recovery_watchdog COMMAND remoe_video_recovery_watchdog_test)

    add_executable(remoe_video_preferences_test tests/video_preferences_test.cpp src/video_preferences.cpp src/video_preferences_controls.cpp)
    target_include_directories(remoe_video_preferences_test PRIVATE src)
    target_compile_definitions(remoe_video_preferences_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _WIN32_WINNT=0x0A00)
    target_compile_options(remoe_video_preferences_test PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/utf-8>)
    target_link_libraries(remoe_video_preferences_test PRIVATE shell32 ole32)
    add_test(NAME video_preferences COMMAND remoe_video_preferences_test)
    set_tests_properties(video_preferences PROPERTIES TIMEOUT 15)

    add_executable(remoe_isolated_worker_test tests/isolated_worker_test.cpp src/isolated_worker.cpp)
    target_include_directories(remoe_isolated_worker_test PRIVATE src)
    target_compile_definitions(remoe_isolated_worker_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
    add_test(NAME isolated_worker COMMAND remoe_isolated_worker_test)
    set_tests_properties(isolated_worker PROPERTIES TIMEOUT 30)

    add_executable(remoe_presentation_gate_test tests/presentation_gate_test.cpp)
    target_include_directories(remoe_presentation_gate_test PRIVATE src)
    add_test(NAME presentation_gate COMMAND remoe_presentation_gate_test)

    add_executable(remoe_video_window_presentation_test tests/video_window_presentation_test.cpp src/video_window.cpp)
    target_include_directories(remoe_video_window_presentation_test PRIVATE src)
    target_compile_definitions(remoe_video_window_presentation_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _WIN32_WINNT=0x0A00)
    target_compile_options(remoe_video_window_presentation_test PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/utf-8>)
    target_link_libraries(remoe_video_window_presentation_test PRIVATE d3d11 dxgi imm32)
    add_test(NAME video_window_presentation COMMAND remoe_video_window_presentation_test)
    set_tests_properties(video_window_presentation PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30 RUN_SERIAL TRUE LABELS "gpu")

    add_executable(remoe_video_window_lifecycle_test tests/video_window_lifecycle_test.cpp src/video_window.cpp)
    target_include_directories(remoe_video_window_lifecycle_test PRIVATE src)
    target_compile_definitions(remoe_video_window_lifecycle_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _WIN32_WINNT=0x0A00)
    target_compile_options(remoe_video_window_lifecycle_test PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/utf-8>)
    target_link_libraries(remoe_video_window_lifecycle_test PRIVATE d3d11 dxgi imm32)
    add_test(NAME video_window_lifecycle COMMAND remoe_video_window_lifecycle_test)
    set_tests_properties(video_window_lifecycle PROPERTIES TIMEOUT 15)

    add_executable(remoe_direct_connection_smoke tests/direct_connection_smoke.cpp)
    target_compile_definitions(remoe_direct_connection_smoke PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
    target_link_libraries(remoe_direct_connection_smoke PRIVATE remoe_webrtc_transport_with_receiver)
    add_test(NAME direct_connection_smoke COMMAND remoe_direct_connection_smoke)
    set_tests_properties(direct_connection_smoke PROPERTIES TIMEOUT 45)

    add_executable(remoe_webrtc_transport_smoke
        tests/webrtc_transport_smoke.cpp)
    target_compile_definitions(remoe_webrtc_transport_smoke PRIVATE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        _WIN32_WINNT=0x0A00)
    target_compile_options(remoe_webrtc_transport_smoke PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
    target_link_libraries(remoe_webrtc_transport_smoke PRIVATE
        remoe_webrtc_transport_with_receiver)
    add_test(NAME webrtc_transport_smoke COMMAND remoe_webrtc_transport_smoke)
    set_tests_properties(webrtc_transport_smoke PROPERTIES TIMEOUT 30)

    add_executable(remoe_webrtc_tcp_bootstrap_smoke
        tests/webrtc_tcp_bootstrap_smoke.cpp)
    target_compile_definitions(remoe_webrtc_tcp_bootstrap_smoke PRIVATE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        _WIN32_WINNT=0x0A00)
    target_compile_options(remoe_webrtc_tcp_bootstrap_smoke PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
    target_link_libraries(remoe_webrtc_tcp_bootstrap_smoke PRIVATE
        remoe_webrtc_transport_with_receiver)
    add_test(NAME webrtc_tcp_bootstrap_smoke COMMAND remoe_webrtc_tcp_bootstrap_smoke)
    set_tests_properties(webrtc_tcp_bootstrap_smoke PROPERTIES TIMEOUT 30)

    add_executable(remoe_webrtc_websocket_signaling_smoke
        tests/webrtc_websocket_signaling_smoke.cpp)
    target_compile_definitions(remoe_webrtc_websocket_signaling_smoke PRIVATE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        _WIN32_WINNT=0x0A00)
    target_compile_options(remoe_webrtc_websocket_signaling_smoke PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /EHsc /utf-8>)
    target_link_libraries(remoe_webrtc_websocket_signaling_smoke PRIVATE
        remoe_webrtc_transport_with_receiver)
endif()
