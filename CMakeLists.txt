# 1. 指定CMake最小版本（不变）
cmake_minimum_required(VERSION 3.15)

# 2. 项目名改为 posix（关键修改1）支持c和c++
project(posix LANGUAGES C CXX)

# 3. C++标准（不变）
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# 4. 源文件变量名改为 POSIX_SRC（关键修改2，和项目名对应）
file(GLOB_RECURSE POSIX_SRC
    "${CMAKE_CURRENT_SOURCE_DIR}/scr/*.c"    # 新增：匹配 .c 文件
    "${CMAKE_CURRENT_SOURCE_DIR}/scr/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/scr/**/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/scr/**/*.c"    # 新增：子目录的 .c 文件
)

# 5. 打印信息同步改为 posix（可选，方便验证）
message("找到的源文件：${POSIX_SRC}")

# 6. 头文件目录（不变）
include_directories("${CMAKE_CURRENT_SOURCE_DIR}/include")

# 7. 构建类型（不变）
set(CMAKE_BUILD_TYPE Debug)

# 8. 可执行文件输出目录（不变，仍为根目录bin）
set(EXECUTABLE_OUTPUT_PATH "${CMAKE_CURRENT_SOURCE_DIR}/bin")
# 自动创建bin目录（不变）
file(MAKE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/bin")

# 9. 生成可执行文件（目标名改为 posix，源文件用 POSIX_SRC，关键修改3）
add_executable(posix ${POSIX_SRC})

# 10. 编译选项（目标名改为 posix，关键修改4）
target_compile_options(posix PRIVATE -Wall -Wextra -g)

# Link required libraries: mosquitto, cjson, sqlite3. On Windows also link ws2_32.
find_package(CURL)
if (WIN32)
    if (CURL_FOUND)
        target_link_libraries(posix PRIVATE mosquitto cjson sqlite3 ws2_32 ${CURL_LIBRARIES})
        include_directories(${CURL_INCLUDE_DIRS})
    else()
        target_link_libraries(posix PRIVATE mosquitto cjson sqlite3 ws2_32)
    endif()
else()
    if (CURL_FOUND)
        target_link_libraries(posix PRIVATE mosquitto cjson sqlite3 ${CURL_LIBRARIES})
        include_directories(${CURL_INCLUDE_DIRS})
    else()
        target_link_libraries(posix PRIVATE mosquitto cjson sqlite3)
    endif()
endif()