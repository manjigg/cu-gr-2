#########
# Setup #
#########

# Specify the minimum version for CMake
cmake_minimum_required(VERSION 2.8)

# Message
message(STATUS "Global Router CUGR 2.0")
message(STATUS ${CMAKE_CURRENT_SOURCE_DIR})
message(STATUS ${PROJECT_SOURCE_DIR})

# Find includes in the build directories
set(CMAKE_INCLUDE_CURRENT_DIR ON)

# Project's name
project(CUGR)

# Set the output folder where your program will be created
set(EXECUTABLE_OUTPUT_PATH ${CMAKE_BINARY_DIR})
set(LIBRARY_OUTPUT_PATH ${CMAKE_BINARY_DIR})

set(CMAKE_CXX_STANDARD 14)

set(PATH_RSYN ${CMAKE_CURRENT_SOURCE_DIR}/../rsyn)
set(PATH_FLUTE ${CMAKE_CURRENT_SOURCE_DIR}/../flute)
set(PATH_CUGR ${CMAKE_CURRENT_SOURCE_DIR})

###################
# Warnings/Errors #
###################

set(CMAKE_CXX_FLAGS  "${CMAKE_CXX_FLAGS} -Werror=return-type")

######################
# Check Dependencies #
######################
set(Boost_USE_STATIC_LIBS ON)
find_package(Boost COMPONENTS system filesystem program_options serialization REQUIRED)

# Native dual-die F2F-JDAG support.  The object model snapshot used to import
# each die in an isolated child process requires Boost.Serialization.
option(CUGR_NATIVE_3D "Build the native dual-die F2F-JDAG router" ON)
# Optional CUDA acceleration for the maze's nearest-pin scan.  Off by default:
# the default route binary stays static and CPU-only.  The GPU build is
# non-static and links the CUDA runtime.
option(CUGR_GPU_SELECT "Build the optional CUDA nearest-pin selection" OFF)
# Optional CUDA dual-die maze search (independent of CUGR_GPU_SELECT).
option(CUGR_GPU_MAZE "Build the optional CUDA dual-die maze solver" OFF)
if(CUGR_NATIVE_3D)
    add_definitions(-DCUGR_NATIVE_3D)
    execute_process(COMMAND git rev-parse HEAD
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        OUTPUT_VARIABLE CUGR_JDAG_COMMIT OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
    if(NOT CUGR_JDAG_COMMIT)
        set(CUGR_JDAG_COMMIT "unknown")
    endif()
    add_definitions(-DCUGR_JDAG_COMMIT="${CUGR_JDAG_COMMIT}")
    add_definitions(-DCUGR_FLUTE_LUT="${PATH_FLUTE}")
endif()
# find_package(Threads)

###############
# Source Code #
###############
file(GLOB_RECURSE SRC_FILES_RSYN
    ${PATH_RSYN}/src/*.cpp
    ${PATH_RSYN}/src/*.cc
    ${PATH_RSYN}/src/*.c)
    
file(GLOB_RECURSE SRC_FILES_FLUTE ${PATH_FLUTE}/*.c)

file(GLOB_RECURSE SRC_FILES_CUGR
    ${PATH_CUGR}/*.cpp
    ${PATH_CUGR}/*.c)

set(SRC_FILES ${SRC_FILES_RSYN} ${SRC_FILES_FLUTE} ${SRC_FILES_CUGR})

#################
# Library Paths #
#################
# Need to come before target is created.

if(${CMAKE_SYSTEM_NAME} MATCHES "Linux")
link_directories(${PATH_RSYN}/lib/linux)
endif()

if(${CMAKE_SYSTEM_NAME} MATCHES "Darwin")
link_directories(${PATH_RSYN}/lib/macosx)
endif()

###########
# Targets #
###########

add_executable(route ${SRC_FILES})

#######################
# Include Directories #
#######################

include_directories(${PATH_RSYN}/src)
include_directories(${PATH_RSYN}/src/rsyn/export)
include_directories(${PATH_RSYN}/include)
include_directories(${PATH_FLUTE})
include_directories(${PATH_CUGR})

#################
# Linker Flags  #
#################

# TODO: set static under release mode only
if(CUGR_GPU_SELECT OR CUGR_GPU_MAZE)
    set_target_properties(route PROPERTIES LINK_FLAGS "-Wl,--whole-archive -rdynamic -lpthread -Wl,--no-whole-archive")
    enable_language(CUDA)
    set(CMAKE_CUDA_STANDARD 14)
    set(CMAKE_CUDA_STANDARD_REQUIRED ON)
    set(CMAKE_CUDA_ARCHITECTURES 80)
    find_package(CUDAToolkit REQUIRED)
    set_property(TARGET route PROPERTY CUDA_ARCHITECTURES 80)
    target_link_libraries(route PRIVATE CUDA::cudart)
else()
    set_target_properties(route PROPERTIES LINK_FLAGS "-static -Wl,--whole-archive -rdynamic -lpthread -Wl,--no-whole-archive")
endif()
if(CUGR_GPU_SELECT)
    target_sources(route PRIVATE native/GpuSelect.cu)
    target_compile_definitions(route PRIVATE HAVE_CUDA_SELECT)
endif()
if(CUGR_GPU_MAZE)
    target_sources(route PRIVATE native/GpuMaze.cu)
    target_compile_definitions(route PRIVATE HAVE_CUDA_MAZE)
endif()

# LEF/DEF
target_link_libraries(route lef)
target_link_libraries(route def)

# Boost
target_include_directories(route PUBLIC ${Boost_INCLUDE_DIR})
target_link_libraries(route ${Boost_LIBRARIES})

#################
# Paper 4 tests #
#################
if(CUGR_NATIVE_3D)
    include(CTest)
    if(BUILD_TESTING)
        add_executable(paper4_dp_equivalence
            ../tests/paper4/dp_equivalence.cpp
            native/UnifiedLayerDP.cpp)
        target_include_directories(paper4_dp_equivalence PRIVATE ${PATH_CUGR})
        add_test(NAME paper4_dp_equivalence COMMAND paper4_dp_equivalence)
        add_executable(paper4_dp_microbench
            ../tests/paper4/dp_microbench.cpp
            native/UnifiedLayerDP.cpp)
        target_include_directories(paper4_dp_microbench PRIVATE ${PATH_CUGR})
        add_test(NAME paper4_dp_microbench
            COMMAND paper4_dp_microbench ${CMAKE_BINARY_DIR}/paper4_dp_microbench.csv)
        add_executable(coroute_math_test
            ../tests/coroute/coroute_math_test.cpp
            native/CorouteMath.cpp)
        target_include_directories(coroute_math_test PRIVATE ${PATH_CUGR})
        add_test(NAME coroute_math_test COMMAND coroute_math_test)
        add_executable(coroute_train
            ../tests/coroute/coroute_train.cpp
            native/CorouteMath.cpp)
        target_include_directories(coroute_train PRIVATE ${PATH_CUGR})
        if(CUGR_GPU_MAZE)
            add_executable(gpu_maze_test
                ../tests/gpu_maze/maze_task_test.cpp
                native/MazeTask.cpp
                native/GpuMaze.cu
                native/GpuMazeHost.cpp)
            target_include_directories(gpu_maze_test PRIVATE ${PATH_CUGR} ${PATH_CUGR}/native)
            set_target_properties(gpu_maze_test PROPERTIES CUDA_ARCHITECTURES 80)
            find_package(Threads REQUIRED)
            target_link_libraries(gpu_maze_test PRIVATE CUDA::cudart Threads::Threads)
            add_test(NAME gpu_maze_test COMMAND gpu_maze_test)
            add_executable(maze_task_runner
                ../tests/gpu_maze/maze_task_runner.cpp
                native/MazeTask.cpp
                native/GpuMaze.cu
                native/GpuMazeHost.cpp)
            target_include_directories(maze_task_runner PRIVATE ${PATH_CUGR} ${PATH_CUGR}/native)
            set_target_properties(maze_task_runner PROPERTIES CUDA_ARCHITECTURES 80)
            find_package(Threads REQUIRED)
            target_link_libraries(maze_task_runner PRIVATE CUDA::cudart Threads::Threads)
        endif()
    endif()
endif()
