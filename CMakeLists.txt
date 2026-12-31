cmake_minimum_required(VERSION 3.16)
project(modbus_fast_poll LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

if(MSVC)
    add_compile_options(/utf-8 /W3)
endif()

# 禁止 in-source 构建：构建产物必须落在源码目录之外
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_BINARY_DIR)
    message(FATAL_ERROR "禁止在源码目录内构建，请用源码外构建目录或运行 build.ps1")
endif()

find_package(Qt6 6.5 REQUIRED COMPONENTS Core Gui Widgets SerialPort Test)

# 资源文件（图标 + 版本信息）
if(MSVC)
    set(APP_RESOURCES ${CMAKE_CURRENT_SOURCE_DIR}/resources/app.rc)
endif()

# ---- 测试开关 ----
# ON （默认）：编译 tests/ 下的 4 个测试 exe，供开发与回归使用。
# OFF        ：只编主程序（发布打包用），build.ps1 -NoTools 传入。
option(MODBUS_BUILD_TESTS "编译 tests/ 下的单元测试" ON)

# ---- 核心静态库：协议 + 串口 IO + 采集引擎 + CSV 导出 ----
set(CORE_SOURCES
    src/PollTypes.h
    src/protocol/Crc16.h
    src/protocol/Crc16.cpp
    src/protocol/ModbusRtu.h
    src/protocol/ModbusRtu.cpp
    src/io/SerialTransport.h
    src/io/WinSerialTransport.h
    src/io/WinSerialTransport.cpp
    src/io/FtdiLatency.h
    src/io/FtdiLatency.cpp
    src/engine/StatsAccumulator.h
    src/engine/StatsAccumulator.cpp
    src/engine/PollEngine.h
    src/engine/PollEngine.cpp
    src/export/CsvExporter.h
    src/export/CsvExporter.cpp
)

add_library(modbus_core STATIC ${CORE_SOURCES})
target_include_directories(modbus_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(modbus_core PUBLIC Qt6::Core winmm cfgmgr32)

# ---- 界面源码（主程序与 GUI 冒烟测试共用）----
set(UI_SOURCES
    src/ui/MainWindow.h
    src/ui/MainWindow.cpp
)

add_executable(modbus_fast_poll WIN32 src/main.cpp ${UI_SOURCES} ${APP_RESOURCES})
target_link_libraries(modbus_fast_poll PRIVATE modbus_core Qt6::Widgets Qt6::SerialPort)

# ---- 命令行接口（控制台程序，供脚本 / AI 调用）----
add_executable(modbus_cli src/cli/CliMain.cpp)
target_link_libraries(modbus_cli PRIVATE modbus_core Qt6::Core Qt6::SerialPort)

# ---- 测试 ----
if(MODBUS_BUILD_TESTS)
    enable_testing()

    foreach(test_name test_protocol test_stats test_engine)
        add_executable(${test_name} tests/${test_name}.cpp tests/FakeTransport.h)
        target_link_libraries(${test_name} PRIVATE modbus_core Qt6::Test)
        add_test(NAME ${test_name} COMMAND ${test_name})
        set_tests_properties(${test_name} PROPERTIES TIMEOUT 60)
    endforeach()

    add_executable(test_cli tests/test_cli.cpp)
    target_link_libraries(test_cli PRIVATE modbus_core Qt6::Test)
    add_dependencies(test_cli modbus_cli)
    add_test(NAME test_cli COMMAND test_cli)
    set_tests_properties(test_cli PROPERTIES TIMEOUT 60
        ENVIRONMENT "MODBUS_CLI_EXE=${CMAKE_CURRENT_BINARY_DIR}/modbus_cli.exe")

    add_executable(test_gui tests/test_gui.cpp ${UI_SOURCES})
    target_link_libraries(test_gui PRIVATE modbus_core Qt6::Widgets Qt6::SerialPort Qt6::Test)
    add_test(NAME test_gui COMMAND test_gui)
    # windeployqt 若已在构建目录部署 platforms/qwindows.dll，Qt 会优先在本地 platforms 目录
    # 找 offscreen 插件而失败（Qt 弹错框阻塞 → 超时）；显式指向 Qt 安装目录的 platforms 插件
    get_filename_component(QT_PLATFORMS_DIR "${Qt6_DIR}/../../../plugins/platforms" ABSOLUTE)
    set_tests_properties(test_gui PROPERTIES TIMEOUT 60
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QPA_PLATFORM_PLUGIN_PATH=${QT_PLATFORMS_DIR}")
else()
    message(STATUS "MODBUS_BUILD_TESTS=OFF：跳过 tests/，仅构建主程序")
endif()
