cmake_minimum_required(VERSION 3.16)
project(reader_fontconv LANGUAGES CXX)

find_package(PkgConfig REQUIRED)
pkg_check_modules(FREETYPE2 REQUIRED freetype2)

add_executable(fontconv main.cpp)
target_compile_features(fontconv PRIVATE cxx_std_17)
target_compile_options(fontconv PRIVATE -Wall -Wextra -Wpedantic)
target_include_directories(fontconv PRIVATE ${FREETYPE2_INCLUDE_DIRS})
target_link_directories(fontconv PRIVATE ${FREETYPE2_LIBRARY_DIRS})
target_link_libraries(fontconv PRIVATE ${FREETYPE2_LIBRARIES})

include(CTest)
if(BUILD_TESTING)
  add_test(NAME fontconv_help COMMAND fontconv --help)
endif()
