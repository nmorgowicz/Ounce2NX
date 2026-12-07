cmake_minimum_required(VERSION 3.20)
project(o2n_mtp CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

add_executable(o2n-mtp main.cpp)
target_compile_definitions(o2n-mtp PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
if(MSVC)
    target_compile_options(o2n-mtp PRIVATE /W4 /utf-8 /EHsc)
endif()
target_link_libraries(o2n-mtp PRIVATE ole32 oleaut32 portabledeviceguids)
