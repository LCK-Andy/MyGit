cmake_minimum_required(VERSION 3.16)
project(MyGit VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(OpenSSL REQUIRED)
find_package(ZLIB REQUIRED)

add_library(mygit_core
    src/util.cpp
    src/object_store.cpp
    src/repository.cpp
)
target_include_directories(mygit_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(mygit_core PUBLIC OpenSSL::Crypto ZLIB::ZLIB)

add_executable(mygit src/main.cpp)
target_link_libraries(mygit PRIVATE mygit_core)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(mygit_core PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(mygit PRIVATE -Wall -Wextra -Wpedantic)
endif()

enable_testing()
add_test(
    NAME cli
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_mygit.sh $<TARGET_FILE:mygit>
)
