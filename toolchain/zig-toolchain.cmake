get_filename_component(ZIG_ROOT "${CMAKE_CURRENT_LIST_DIR}" ABSOLUTE)

set(CMAKE_C_COMPILER "${ZIG_ROOT}/zig-cc" CACHE FILEPATH "Zig C compiler")
set(CMAKE_CXX_COMPILER "${ZIG_ROOT}/zig-cxx" CACHE FILEPATH "Zig C++ compiler")
set(CMAKE_AR "${ZIG_ROOT}/zig-ar" CACHE FILEPATH "Zig archiver")
set(CMAKE_RANLIB "${ZIG_ROOT}/zig-ranlib" CACHE FILEPATH "Zig ranlib")

set(CMAKE_C_FLAGS_INIT "-target x86_64-linux-gnu")
set(CMAKE_CXX_FLAGS_INIT "-target x86_64-linux-gnu")
set(CMAKE_EXE_LINKER_FLAGS_INIT "-target x86_64-linux-gnu")
