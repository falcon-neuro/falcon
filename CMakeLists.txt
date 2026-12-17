cmake_minimum_required(VERSION 3.27)
# Falcon's version, set by hand before a release: the release's date as year, month and day. The
# release's tag is this with a v in front.
project(falcon VERSION 26.11.21 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# The system's own GCC is older, and it is what CMake finds when it is run without scripts/cmake.sh.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 16)
    message(FATAL_ERROR
        "Falcon needs GCC 16 or newer, and this is GCC ${CMAKE_CXX_COMPILER_VERSION}. "
        "Fetch it with scripts/setup/fetch_gcc.sh and configure with scripts/cmake.sh.")
endif()

# Generate compile_commands.json for IDEs like VS Code
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# Store FetchContent dependencies in a central cache outside the build folder
set(FETCHCONTENT_BASE_DIR "${CMAKE_HOME_DIRECTORY}/.cache" CACHE PATH "")
# Prevent compiler-specific flags from being automatically appended to shared library link commands
set(CMAKE_SHARED_LIBRARY_LINK_CXX_FLAGS "")

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE "Release" CACHE STRING "Choose the type of build." FORCE)
endif()

message(STATUS "Build type: ${CMAKE_BUILD_TYPE}")

include(FetchContent)

FetchContent_Declare(
    glfw
    URL https://github.com/glfw/glfw/archive/refs/tags/3.5.1.zip
)
FetchContent_MakeAvailable(glfw)
# Hands over the modifiers that the keys held down make on the desktop (see
# src/ui/common/desktop_modifiers.cpp). It reads GLFW's own state, so it is built as a part of GLFW,
# with its flags and headers.
set(FALCON_GLFW_MODIFIERS_CODE "${CMAKE_BINARY_DIR}/generated/glfw_modifiers.c")
file(CONFIGURE OUTPUT ${FALCON_GLFW_MODIFIERS_CODE} CONTENT
"#include \"internal.h\"
int falcon_glfw_modifiers(void);
int falcon_glfw_modifiers(void)
{
    return (int)_glfw.wl.xkb.modifiers;
}
" @ONLY)
target_sources(glfw PRIVATE ${FALCON_GLFW_MODIFIERS_CODE})

FetchContent_Declare(
    imgui
    URL https://github.com/ocornut/imgui/archive/refs/tags/v1.92.9b.zip
)

FetchContent_Declare(
    glad
    URL https://github.com/Dav1dde/glad/archive/refs/tags/v2.0.8.zip
)

FetchContent_MakeAvailable(imgui)

find_package(OpenGL REQUIRED)

add_library(imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_glfw.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp
)

# The backend takes the physical Ctrl key for Ctrl, whatever the desktop makes of it:
# falcon_key_state in src/ui/common/desktop_modifiers.cpp answers in GLFW's place.
set_source_files_properties(${imgui_SOURCE_DIR}/backends/imgui_impl_glfw.cpp
    PROPERTIES COMPILE_DEFINITIONS glfwGetKey=falcon_key_state
)

target_include_directories(imgui PUBLIC
    ${imgui_SOURCE_DIR}
    ${imgui_SOURCE_DIR}/backends
)

FetchContent_MakeAvailable(glad)

add_subdirectory("${glad_SOURCE_DIR}/cmake" glad_cmake)

glad_add_library(glad_gl_core_46 STATIC API gl:core=4.6)

target_link_libraries(imgui PUBLIC
    glfw
    OpenGL::GL
    glad_gl_core_46
)

# The decoder of the PNG pictures the UI loads (see src/ui/common/pictures.cpp). stb_image.h holds
# its code beside its declarations: the code is compiled once, here, apart from Falcon's own
# warnings, and for PNG alone.
FetchContent_Declare(
    stb
    URL https://github.com/nothings/stb/archive/6b5799bae8a1fe3792691ef4b72ae26434c3e799.zip
)
FetchContent_MakeAvailable(stb)
set(FALCON_STB_IMAGE_CODE "${CMAKE_BINARY_DIR}/generated/stb_image_code.c")
file(CONFIGURE OUTPUT ${FALCON_STB_IMAGE_CODE} CONTENT
"#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#include <stb_image.h>
" @ONLY)
add_library(stb_image STATIC ${FALCON_STB_IMAGE_CODE})
target_include_directories(stb_image SYSTEM PUBLIC ${stb_SOURCE_DIR})
# Kept out of the list the lint reads, as pipeline_file_test is, for the reason given there.
set_target_properties(stb_image PROPERTIES EXPORT_COMPILE_COMMANDS OFF)

add_executable(falcon
    src/main.cpp
)

target_compile_options(falcon PRIVATE
    -mavx2
    -mfma
    -Wall
    -Wextra
    -Wpedantic
    -Wconversion
    -Wsign-conversion
    -Wshadow
    -Wnon-virtual-dtor
    -Wcast-align
    -Wunused
    -Woverloaded-virtual
    -Wnull-dereference
    -Wdouble-promotion
    -Wformat=2
    -Werror
    -ftrivial-auto-var-init=pattern
    # A multiply and an add fuse into one instruction only inside one expression, whichever
    # compiler builds Falcon. GCC's own default also fuses across expressions, which rounds
    # differently from what a reference script computes.
    -ffp-contract=on
    # GCC warns wherever a SIMD vector type such as __m512 is a template argument, e.g. in a
    # std::array of vectors, because it drops there the attribute that lets a pointer of that type
    # read memory of any type. Falcon passes vectors by value and reads memory through intrinsics
    # on float*, so it never relies on that attribute.
    $<$<CXX_COMPILER_ID:GNU>:-Wno-ignored-attributes>
    $<$<CXX_COMPILER_ID:GNU>:-freflection>
    $<$<CXX_COMPILER_ID:Clang>:-stdlib=libc++>
    $<$<CONFIG:Debug>:-O0 -g>
    $<$<CONFIG:Profile>:-O3 -g -fno-omit-frame-pointer -mno-omit-leaf-frame-pointer -march=native>
    $<$<CONFIG:Release>:-O3 -march=native -fno-omit-frame-pointer -mno-omit-leaf-frame-pointer>
)

target_link_options(falcon PRIVATE
    $<$<CXX_COMPILER_ID:Clang>:-stdlib=libc++>
    $<$<CXX_COMPILER_ID:Clang>:-fuse-ld=lld>
)

# The fetched GCC (scripts/setup/fetch_gcc.sh) is newer than the system's, and so is its C++
# library, which sits in its own folder: the program is told where, or it would load the
# system's older one and not start.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    cmake_path(GET CMAKE_CXX_COMPILER PARENT_PATH FALCON_GCC_BIN_DIRECTORY)
    cmake_path(SET FALCON_GCC_LIBRARY_DIRECTORY NORMALIZE
               "${FALCON_GCC_BIN_DIRECTORY}/../lib/x86_64-linux-gnu")
    target_link_options(falcon PRIVATE "-Wl,-rpath,${FALCON_GCC_LIBRARY_DIRECTORY}")
endif()

target_compile_definitions(falcon PRIVATE
    _GLIBCXX_ASSERTIONS=1
    LIBCXX_ENABLE_HARDENING=1
    FALCON_VERSION="v${PROJECT_VERSION}"
    FALCON_BUILD_DIRECTORY="${CMAKE_BINARY_DIR}"
)

target_include_directories(falcon PRIVATE src)

# Each extension brings a CMakeLists.txt that declares what its processors need, e.g. a vendor's
# SDK, as targets of its own; every pipeline links them, and the list of processors reads the
# extension's files with their include directories.
file(GLOB FALCON_EXTENSION_CMAKE_FILES ${CMAKE_SOURCE_DIR}/src/processors/custom/*/CMakeLists.txt)
set(FALCON_EXTENSION_TARGETS "")
foreach(FALCON_EXTENSION_CMAKE_FILE ${FALCON_EXTENSION_CMAKE_FILES})
    cmake_path(GET FALCON_EXTENSION_CMAKE_FILE PARENT_PATH FALCON_EXTENSION_DIRECTORY)
    add_subdirectory(${FALCON_EXTENSION_DIRECTORY})
    get_property(FALCON_TARGETS_OF_EXTENSION DIRECTORY ${FALCON_EXTENSION_DIRECTORY}
                 PROPERTY BUILDSYSTEM_TARGETS)
    list(APPEND FALCON_EXTENSION_TARGETS ${FALCON_TARGETS_OF_EXTENSION})
endforeach()
set(FALCON_EXTENSION_INCLUDE_FLAGS "")
foreach(FALCON_EXTENSION_TARGET ${FALCON_EXTENSION_TARGETS})
    set(FALCON_EXTENSION_INCLUDES
        "$<TARGET_PROPERTY:${FALCON_EXTENSION_TARGET},INTERFACE_INCLUDE_DIRECTORIES>")
    # $<SEMICOLON>: a plain one would split this list entry before the expression is evaluated.
    list(APPEND FALCON_EXTENSION_INCLUDE_FLAGS
         "$<$<BOOL:${FALCON_EXTENSION_INCLUDES}>:-isystem$<JOIN:${FALCON_EXTENSION_INCLUDES},$<SEMICOLON>-isystem>>")
    # Only for the lint, which reads an extension's files with falcon's compile command; falcon
    # itself includes none of them.
    target_include_directories(falcon SYSTEM PRIVATE ${FALCON_EXTENSION_INCLUDES})
endforeach()

# HDF5 writes MATLAB's .mat files (see src/core/mat_file.cpp).
find_package(PkgConfig REQUIRED)
pkg_check_modules(FALCON_HDF5 REQUIRED IMPORTED_TARGET hdf5-serial)
# Only for the lint, as an extension's include directories above.
target_include_directories(falcon SYSTEM PRIVATE ${FALCON_HDF5_INCLUDE_DIRS})
list(TRANSFORM FALCON_HDF5_INCLUDE_DIRS PREPEND "-isystem" OUTPUT_VARIABLE FALCON_HDF5_INCLUDE_FLAGS)

# The list of processors for the UI and the generator, read from the processors' source by
# src/ui/pipeline_designer/list_processors.py. It is made again when a processor is added or changed.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
# Always clang, whichever compiler builds Falcon: the script reads the syntax tree that clang prints.
find_program(FALCON_CLANG NAMES clang++ REQUIRED)
file(GLOB FALCON_PROCESSOR_SOURCES CONFIGURE_DEPENDS
     ${CMAKE_SOURCE_DIR}/src/processors/*.cpp
     ${CMAKE_SOURCE_DIR}/src/processors/custom/*/*.cpp)
file(GLOB FALCON_ENGINE_SOURCES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/src/core/*.cpp)
set(FALCON_ALL_PROCESSORS_FILE "${CMAKE_BINARY_DIR}/generated/all_processors.cpp")
add_custom_command(
    OUTPUT ${FALCON_ALL_PROCESSORS_FILE}
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/src/ui/pipeline_designer/list_processors.py
            --clang ${FALCON_CLANG}
            --source-root ${CMAKE_SOURCE_DIR}/src
            --output ${FALCON_ALL_PROCESSORS_FILE}
            ${FALCON_PROCESSOR_SOURCES}
            -- -std=c++26 -stdlib=libc++ -mavx2 -mfma -march=native -I ${CMAKE_SOURCE_DIR}/src
            ${FALCON_EXTENSION_INCLUDE_FLAGS} ${FALCON_HDF5_INCLUDE_FLAGS}
    DEPENDS ${CMAKE_SOURCE_DIR}/src/ui/pipeline_designer/list_processors.py
            ${FALCON_PROCESSOR_SOURCES}
            ${FALCON_ENGINE_SOURCES}
    COMMAND_EXPAND_LISTS
    VERBATIM
    COMMENT "Listing the processors into ${FALCON_ALL_PROCESSORS_FILE}"
)
add_custom_target(falcon_all_processors DEPENDS ${FALCON_ALL_PROCESSORS_FILE})
add_dependencies(falcon falcon_all_processors)
target_include_directories(falcon PRIVATE ${CMAKE_BINARY_DIR}/generated)

target_link_libraries(falcon PRIVATE
    imgui
    stb_image
    pthread
    rt
    uring
)

# The test of the pipeline's writer and reader, a program of its own that needs none of the UI's
# libraries. It is built as falcon is, and src/tests/ui/pipeline_file/run.py runs it.
add_executable(pipeline_file_test
    src/tests/ui/pipeline_file/pipeline_file_test.cpp
)
target_compile_options(pipeline_file_test PRIVATE $<TARGET_PROPERTY:falcon,COMPILE_OPTIONS>)
target_compile_definitions(pipeline_file_test PRIVATE
    $<TARGET_PROPERTY:falcon,COMPILE_DEFINITIONS>
)
target_link_options(pipeline_file_test PRIVATE $<TARGET_PROPERTY:falcon,LINK_OPTIONS>)
target_include_directories(pipeline_file_test PRIVATE src ${CMAKE_BINARY_DIR}/generated)
add_dependencies(pipeline_file_test falcon_all_processors)
# The lint borrows falcon's compile command for every file that has none of its own, which
# finds the UI's libraries. With a second command in the list it would borrow this one for
# some of the UI's files, and not find them.
set_target_properties(pipeline_file_test PROPERTIES EXPORT_COMPILE_COMMANDS OFF)

# The program that writes the .mat files which src/tests/mat_file/run.py checks.
add_executable(mat_file_test
    src/tests/mat_file/mat_file_test.cpp
)
target_compile_options(mat_file_test PRIVATE $<TARGET_PROPERTY:falcon,COMPILE_OPTIONS>)
target_compile_definitions(mat_file_test PRIVATE $<TARGET_PROPERTY:falcon,COMPILE_DEFINITIONS>)
target_link_options(mat_file_test PRIVATE $<TARGET_PROPERTY:falcon,LINK_OPTIONS>)
target_include_directories(mat_file_test PRIVATE src)
target_link_libraries(mat_file_test PRIVATE PkgConfig::FALCON_HDF5)
# Kept out of the list the lint reads, as pipeline_file_test is, for the reason given there.
set_target_properties(mat_file_test PROPERTIES EXPORT_COMPILE_COMMANDS OFF)

# How the app's Compile button builds a pipeline (see src/ui/pipeline_designer/pipeline_build.cpp).
# The app runs this target's compile and link command itself, on each pipeline in a folder of its
# own, so that compiles run at once; the target is never built. CMake's file API describes it with
# every extension's flags resolved, and write_pipeline_commands.py writes the command from that
# description into a file that the app is compiled with.
set(FALCON_PIPELINE_SOURCE "${CMAKE_BINARY_DIR}/pipeline/pipeline.cpp")
set_source_files_properties(${FALCON_PIPELINE_SOURCE} PROPERTIES GENERATED TRUE)
add_executable(falcon_pipeline EXCLUDE_FROM_ALL ${FALCON_PIPELINE_SOURCE})
target_compile_options(falcon_pipeline PRIVATE $<TARGET_PROPERTY:falcon,COMPILE_OPTIONS>)
target_compile_definitions(falcon_pipeline PRIVATE
    $<TARGET_PROPERTY:falcon,COMPILE_DEFINITIONS>
)
target_link_options(falcon_pipeline PRIVATE $<TARGET_PROPERTY:falcon,LINK_OPTIONS>)
target_include_directories(falcon_pipeline PRIVATE src)
target_link_libraries(falcon_pipeline PRIVATE
    pthread rt uring PkgConfig::FALCON_HDF5 ${FALCON_EXTENSION_TARGETS}
)
set_target_properties(falcon_pipeline PROPERTIES EXPORT_COMPILE_COMMANDS OFF)
# Asked from here, not through query files written during the configuration: CMake reads those
# before the configuration starts, so a new build folder would get no reply on its first one.
cmake_file_api(QUERY API_VERSION 1 CODEMODEL 2 TOOLCHAINS 1)
set(FALCON_PIPELINE_COMMANDS_FILE "${CMAKE_BINARY_DIR}/generated/pipeline_commands.cpp")
# Run on every build, since the file API's reply changes name with each configuration; the script
# rewrites its file only when the command changes.
add_custom_target(falcon_pipeline_commands
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/src/ui/pipeline_designer/write_pipeline_commands.py
            --reply ${CMAKE_BINARY_DIR}/.cmake/api/v1/reply
            --target falcon_pipeline
            --output ${FALCON_PIPELINE_COMMANDS_FILE}
    BYPRODUCTS ${FALCON_PIPELINE_COMMANDS_FILE}
    VERBATIM
    COMMENT "Writing the command that compiles a pipeline into ${FALCON_PIPELINE_COMMANDS_FILE}"
)
add_dependencies(falcon falcon_pipeline_commands)

# Any one pipeline file built without the app, for the editor's launch configurations
# (scripts/build_pipeline_file.sh). The source is one line that includes that file, so that the
# debugger's lines are the file's own and its breakpoints are hit. -O3 is the code that pipelines
# run with; -Og steps as the source reads. Neither is built with the rest.
set(FALCON_DEBUG_PIPELINE_SOURCE "${CMAKE_BINARY_DIR}/debug_pipeline/pipeline.cpp")
set_source_files_properties(${FALCON_DEBUG_PIPELINE_SOURCE} PROPERTIES GENERATED TRUE)
function(falcon_add_debug_pipeline target_name optimisation_flag)
    add_executable(${target_name} EXCLUDE_FROM_ALL ${FALCON_DEBUG_PIPELINE_SOURCE})
    # GCC takes the last -O it is given, so this one overrides the build type's.
    target_compile_options(${target_name} PRIVATE
        $<TARGET_PROPERTY:falcon,COMPILE_OPTIONS>
        ${optimisation_flag}
        -g
    )
    target_compile_definitions(${target_name} PRIVATE
        $<TARGET_PROPERTY:falcon,COMPILE_DEFINITIONS>
    )
    target_link_options(${target_name} PRIVATE $<TARGET_PROPERTY:falcon,LINK_OPTIONS>)
    target_include_directories(${target_name} PRIVATE src)
    target_link_libraries(${target_name} PRIVATE
        pthread rt uring PkgConfig::FALCON_HDF5 ${FALCON_EXTENSION_TARGETS}
    )
    set_target_properties(${target_name} PROPERTIES EXPORT_COMPILE_COMMANDS OFF)
endfunction()
falcon_add_debug_pipeline(falcon_debug_pipeline -O3)
falcon_add_debug_pipeline(falcon_debug_pipeline_og -Og)
