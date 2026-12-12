cmake_minimum_required(VERSION 3.18)
project(RadRayMetadataSample LANGUAGES CXX)
find_package(RadRayDXC CONFIG REQUIRED COMPONENTS Compiler Headers Validator Probe)
if(NOT RadRayDXC_ABI EQUAL 6 OR NOT RadRayDXC_METADATA_SCHEMA EQUAL 12)
  message(FATAL_ERROR "This sample requires the ABI 6, metadata 12 SDK")
endif()

add_executable(radray_sample main.cpp)
target_compile_features(radray_sample PRIVATE cxx_std_17)
target_link_libraries(radray_sample PRIVATE RadRayDXC::Compiler)
if(WIN32)
  foreach(lib Compiler Validator)
    add_custom_command(TARGET radray_sample POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
              $<TARGET_FILE:RadRayDXC::${lib}> $<TARGET_FILE_DIR:radray_sample>)
  endforeach()
endif()
enable_testing()
add_test(NAME sdk_consumer COMMAND radray_sample)
add_test(NAME sdk_probe COMMAND RadRayDXC::Probe
         ${CMAKE_CURRENT_SOURCE_DIR}/compute.hlsl 60 3 --json)
