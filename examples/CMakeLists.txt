cmake_minimum_required(VERSION 3.21)
project(QuirewiseTiffConsumer C)

# Minimal downstream project: consumes only the installed public package.
find_package(QuirewiseTiff 0.9 CONFIG REQUIRED)

add_executable(qwtiff_consumer consumer.c)
target_compile_features(qwtiff_consumer PRIVATE c_std_11)
target_link_libraries(qwtiff_consumer PRIVATE Quirewise::Tiff)
