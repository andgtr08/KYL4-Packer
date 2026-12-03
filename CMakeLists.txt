cmake_minimum_required (VERSION 3.15)

if (WIN32)
    set(VCPKG_TARGET_TRIPLET "x64-windows-static" CACHE STRING "VCPKG Target Triplet to use")
endif()

project("ZArchive"
    VERSION "0.1.2"
    DESCRIPTION "Library for creating LZ4-compressed KYL4 archives and reading ZArchive files"
    HOMEPAGE_URL "https://github.com/andgtr08/KYL4-Packer"
)

list(APPEND CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake")

include(GNUInstallDirs)

set(SOURCE_FILES_LIB
    src/zarchivewriter.cpp
    src/zarchivereader.cpp
    src/sha_256.c
)

# build static library
add_library (zarchive ${SOURCE_FILES_LIB})
add_library (ZArchive::zarchive ALIAS zarchive)
target_compile_features(zarchive PUBLIC cxx_std_20)
set_target_properties(zarchive PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    VERSION "${PROJECT_VERSION}"
    SOVERSION "${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}"
)

target_include_directories(zarchive
    PUBLIC
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
        $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
)

# KYL4 uses LZ4 HC blocks. Keep the original ZArchive reader compatible with
# existing Zstandard archives. Compile the bundled LZ4 sources into the library
# so consumers do not need a separate LZ4 installation.
set(LZ4_SOURCE_DIR "${PROJECT_SOURCE_DIR}/third_party/lz4")
target_sources(zarchive PRIVATE
    "${LZ4_SOURCE_DIR}/lz4.c"
    "${LZ4_SOURCE_DIR}/lz4hc.c"
)
target_include_directories(zarchive PRIVATE "${LZ4_SOURCE_DIR}")
find_package(zstd MODULE QUIET)
find_package(Threads REQUIRED)
target_link_libraries(zarchive PRIVATE Threads::Threads)
if (zstd_FOUND)
    target_link_libraries(zarchive PRIVATE zstd::zstd)
    target_compile_definitions(zarchive PRIVATE ZARCHIVE_HAS_ZSTD=1)
    set(ZARCHIVE_PC_REQUIRES "libzstd")
else()
    message(STATUS "Zstandard not found; building KYL4 support without legacy ZArchive decompression")
    set(ZARCHIVE_PC_REQUIRES "")
endif()

# standalone executable
add_executable (zarchiveTool src/main.cpp)
set_property(TARGET zarchiveTool PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set_target_properties(zarchiveTool PROPERTIES OUTPUT_NAME "KYL4-Packer")
target_link_libraries(zarchiveTool PRIVATE zarchive)

# install
install(DIRECTORY include/zarchive/ DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/zarchive" FILES_MATCHING PATTERN "zarchive*.h")
install(TARGETS zarchive)
install(TARGETS zarchiveTool)

# pkg-config
include(JoinPaths) # can be replaced by cmake_path(APPEND) in CMake 3.20
join_paths(PKGCONFIG_INCLUDEDIR "\${prefix}" "${CMAKE_INSTALL_INCLUDEDIR}")
join_paths(PKGCONFIG_LIBDIR "\${prefix}" "${CMAKE_INSTALL_LIBDIR}")

configure_file("zarchive.pc.in" "zarchive.pc" @ONLY)
install(
    FILES "${CMAKE_CURRENT_BINARY_DIR}/zarchive.pc"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/pkgconfig"
)
