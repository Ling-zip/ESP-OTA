# The following five lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.22)

# 只注册根目录下的 lcd 文件夹为组件（组件名 = lcd）
# 注意 1：components/ 目录是 ESP-IDF 自动扫描的，不需要写在这里
# 注意 2：EXTRA_COMPONENT_DIRS 是赋值不是追加，多个目录要用分号写在同一行
#set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/lcd")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# "Trim" the build. Include the minimal set of components, main, and anything it depends on.精简构建产物
idf_build_set_property(MINIMAL_BUILD ON)
project(sample_project)
