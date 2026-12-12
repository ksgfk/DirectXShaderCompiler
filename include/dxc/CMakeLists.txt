include(HCT)

add_hlsl_hctgen(HLSLIntrinsicOp OUTPUT HlslIntrinsicOp.h)

set(HLSL_TEST_DATA_DIR ${LLVM_SOURCE_DIR}/tools/clang/test/HLSL/)
set(EXEC_TEST_DATA_DIR ${LLVM_SOURCE_DIR}/tools/clang/unittests/HLSLExec/)

configure_file(
  ${LLVM_MAIN_INCLUDE_DIR}/dxc/Test/TestConfig.h.in
  ${LLVM_INCLUDE_DIR}/dxc/Test/TestConfig.h
  )

configure_file(
  ${CMAKE_CURRENT_SOURCE_DIR}/config.h.cmake
  ${LLVM_INCLUDE_DIR}/dxc/config.h
  )

add_subdirectory(DXIL)
add_subdirectory(DxilContainer)
add_subdirectory(Support)
add_subdirectory(Tracing)

set(LLVM_TARGET_DEFINITIONS RadRayMetadata.td)
tablegen(RADRAY radray_records.h -gen-radray-records)
tablegen(RADRAY radray_visitors.h -gen-radray-visitors)
tablegen(RADRAY radray_metadata_internal.h -gen-radray-internal)
tablegen(RADRAY RadRayRecords.md -gen-radray-doc)
add_public_tablegen_target(RadRayMetadataGen)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/RadRayRecords.md
    DESTINATION share/doc/RadRayDXC COMPONENT dxc-headers)

set(DXC_PUBLIC_HEADERS
    ${CMAKE_CURRENT_BINARY_DIR}/config.h
    ${CMAKE_CURRENT_SOURCE_DIR}/dxcapi.h
    ${CMAKE_CURRENT_SOURCE_DIR}/dxcapi_radrayext.h
    ${CMAKE_CURRENT_SOURCE_DIR}/radray_requests.h
    ${CMAKE_CURRENT_SOURCE_DIR}/radray_metadata.h
    ${CMAKE_CURRENT_BINARY_DIR}/radray_records.h
    ${CMAKE_CURRENT_BINARY_DIR}/radray_visitors.h
    ${CMAKE_CURRENT_SOURCE_DIR}/dxcerrors.h
    ${CMAKE_CURRENT_SOURCE_DIR}/dxcisense.h)

if (NOT WIN32)
  set(DXC_PLATFORM_PUBLIC_HEADERS ${CMAKE_CURRENT_SOURCE_DIR}/WinAdapter.h)
endif()

add_custom_target(dxc-headers)
add_dependencies(dxc-headers RadRayMetadataGen)

install(FILES 
    ${DXC_PUBLIC_HEADERS}
    ${DXC_PLATFORM_PUBLIC_HEADERS}
    DESTINATION include/dxc
    COMPONENT dxc-headers
    )

add_custom_target(install-dxc-headers
    DEPENDS dxc-headers
    COMMAND "${CMAKE_COMMAND}"
            -DCMAKE_INSTALL_COMPONENT=dxc-headers
            -P "${CMAKE_BINARY_DIR}/cmake_install.cmake")
