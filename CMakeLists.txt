cmake_minimum_required(VERSION 3.21)
project(WeComReception CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(MSVC)
  # 静态链接 CRT：单 exe 分发，不依赖 VC 运行库；体积与内存都更小
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  add_compile_options(/utf-8 /W3)
endif()

include(FetchContent)

FetchContent_Declare(minhook
  GIT_REPOSITORY https://github.com/TsudaKageyu/minhook.git
  GIT_TAG v1.3.4)
FetchContent_Declare(nlohmann_json
  URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz)
FetchContent_MakeAvailable(minhook nlohmann_json)

# 注入端：helper.dll，运行在企业微信进程内
add_library(wecom-reception-helper SHARED
  src/helper/dllmain.cpp)
target_include_directories(wecom-reception-helper PRIVATE src)
target_link_libraries(wecom-reception-helper PRIVATE
  minhook nlohmann_json::nlohmann_json psapi version)

# 把 helper.dll 嵌入采集端 exe（转成字节数组头文件），运行时释放到
# 临时目录再注入，这样发布物就是单个 exe，不需要 zip 里 exe+dll 两个文件。
add_custom_command(
  OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/helper_embedded.h"
  COMMAND ${CMAKE_COMMAND}
    -DINPUT=$<TARGET_FILE:wecom-reception-helper>
    -DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/helper_embedded.h
    -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_file.cmake
  DEPENDS wecom-reception-helper
          ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_file.cmake)

# 采集端：Windows exe，负责注入管理、IPC、HTTP 接口
add_executable(wecom-reception-collector
  src/collector/main.cpp
  "${CMAKE_CURRENT_BINARY_DIR}/helper_embedded.h")
target_include_directories(wecom-reception-collector PRIVATE
  src "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(wecom-reception-collector PRIVATE
  nlohmann_json::nlohmann_json version winhttp ws2_32 bcrypt gdiplus advapi32 shell32 ole32 uuid)
if(MSVC)
  # GUI 子系统：双击打开是窗口界面，不弹控制台黑框
  target_link_options(wecom-reception-collector PRIVATE
    /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup)
endif()
