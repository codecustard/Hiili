include(./.env.cmake OPTIONAL RESULT_VARIABLE LOCAL_ENV)
message(STATUS "Local .env.cmake: ${LOCAL_ENV}")

cmake_minimum_required(VERSION 3.11.0)

set(NAME Hiili)

message(STATUS "using ${CMAKE_GENERATOR}")
if (CMAKE_GENERATOR STREQUAL "MinGW Makefiles")
    if (NOT MINGW_PATH) 
      message(FATAL_ERROR "MINGW_PATH not set in .env.cmake")
    endif()
    set(USE_MINGW "True")
    set(CMAKE_C_COMPILER ${MINGW_PATH}/bin/gcc.exe)
    set(CMAKE_CXX_COMPILER  ${MINGW_PATH}/bin/g++.exe)
endif()

project(${NAME} VERSION 1.9.0)

# Optimized unless asked otherwise: terrain meshing and generation are far too slow without it.
if (NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()
# Line tables in every build (no effect on the code made): a crash's address in hiili-crash.txt, or a profile, then
# turns into a file and line (addr2line, perf).
if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_compile_options(-g1)
endif()
# The same floating point results from a client and a server however each was built: the server steps a player with the
# code the client predicted it with (Net::MoveClaim), so a fused multiply-add on one side only would put them apart. No
# errno from the math functions either (sqrt and floor are inlined then; the values are the same).
if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-ffp-contract=off> $<$<COMPILE_LANGUAGE:CXX>:-fno-math-errno>)
endif()
# Exploit mitigations, in every program and library built here (Cyber Resilience Act, Annex I Part I (2)(k); docs/cra/
# risk-assessment.md, T17 and A7): a stack protector, _FORTIFY_SOURCE's checked copies, ASLR (with high entropy) and a
# stack and heap that do not run; on Linux the program is position independent with full RELRO too. tools/hardening.cmake
# checks a built program for them, and the packaging scripts run it before they pack one.
option(HIILI_HARDENING "Compiler and linker hardening (stack protector, _FORTIFY_SOURCE, ASLR, DEP, PIE, RELRO): off only to measure what it costs" ON)
if (HIILI_HARDENING)
  if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    include(CheckCXXCompilerFlag)
    add_compile_options(-fstack-protector-strong)
    # (_FORTIFY_SOURCE needs the optimizer, so not in a Debug build. -U first: some distributions' compilers define it
    # themselves, at another level.)
    add_compile_options($<$<NOT:$<CONFIG:Debug>>:-U_FORTIFY_SOURCE> $<$<NOT:$<CONFIG:Debug>>:-D_FORTIFY_SOURCE=2>)
    if (WIN32)
      # MinGW: the checks' failure handlers are in libssp. The static one, at the end of every link, so a program needs no
      # libssp DLL (-fstack-protector is left off the link: GCC would add -lssp, the DLL's import library).
      string(APPEND CMAKE_C_STANDARD_LIBRARIES " -l:libssp.a")
      string(APPEND CMAKE_CXX_STANDARD_LIBRARIES " -l:libssp.a")
      add_link_options(-Wl,--dynamicbase,--high-entropy-va,--nxcompat)
    else()
      add_compile_options(-fPIE)
      add_link_options(-pie -Wl,-z,relro,-z,now,-z,noexecstack)
      check_cxx_compiler_flag(-fstack-clash-protection HIILI_HAS_STACK_CLASH_PROTECTION)
      if (HIILI_HAS_STACK_CLASH_PROTECTION)
        add_compile_options(-fstack-clash-protection)
      endif()
      if (CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|amd64|i.86")
        # Control-flow protection (Intel CET's indirect branch tracking and shadow stack), where the processor and the
        # kernel enforce it.
        check_cxx_compiler_flag(-fcf-protection=full HIILI_HAS_CF_PROTECTION)
        if (HIILI_HAS_CF_PROTECTION)
          add_compile_options(-fcf-protection=full)
        endif()
      endif()
    endif()
  elseif (MSVC)
    add_compile_options(/GS /guard:cf)
    add_link_options(/guard:cf /DYNAMICBASE /HIGHENTROPYVA /NXCOMPAT)
  endif()
endif()
message(STATUS "Hardening: ${HIILI_HARDENING}")
# For a build that runs only where it is built (the server hiili-server-linux.sh builds and starts in place): the
# processor's own instructions, and link-time optimisation, which inlines across the files (the terrain's reads into the
# movement, say). Not for a client package: a native build does not run on another processor.
option(HIILI_NATIVE "Compile for this machine's processor (-march=native): only for a build that runs where it is built" OFF)
option(HIILI_LTO "Link-time optimisation (a slower link)" OFF)
if (HIILI_NATIVE AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_compile_options($<$<COMPILE_LANGUAGE:C>:-march=native> $<$<COMPILE_LANGUAGE:CXX>:-march=native>)
endif()
if (HIILI_LTO)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT HIILI_LTO_OK OUTPUT HIILI_LTO_WHY LANGUAGES C CXX)
    if (HIILI_LTO_OK)
        set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ON)
    else()
        message(WARNING "Link-time optimisation is not available here: ${HIILI_LTO_WHY}")
    endif()
endif()
message(STATUS "Native build: ${HIILI_NATIVE}, LTO: ${HIILI_LTO}")
# A vector of doubles (a position in the world) turns into floats only where the code says so: far out in the world,
# floats lose millimeters (see Scene/transform.hpp).
add_compile_definitions(GLM_FORCE_EXPLICIT_CTOR)

# OFF builds only the headless HiiliServer (plus the shared code and ENet), so a server machine
# needs neither the Vulkan SDK nor GLFW: cmake -S . -B build-server -DHIILI_BUILD_CLIENT=OFF
option(HIILI_BUILD_CLIENT "Build the Vulkan client (needs the Vulkan SDK and GLFW)" ON)
message(STATUS "Build client: ${HIILI_BUILD_CLIENT}")

if (HIILI_BUILD_CLIENT)
  # 1. Set VULKAN_SDK_PATH in .env.cmake to target specific vulkan version
  if (DEFINED VULKAN_SDK_PATH)
    set(Vulkan_INCLUDE_DIRS "${VULKAN_SDK_PATH}/Include") # 1.1 Make sure this include path is correct
    set(Vulkan_LIBRARIES "${VULKAN_SDK_PATH}/Lib") # 1.2 Make sure lib path is correct
    set(Vulkan_FOUND "True")
  else()
    find_package(Vulkan REQUIRED) # throws error if could not find Vulkan
    message(STATUS "Found Vulkan: $ENV{VULKAN_SDK}")
  endif()
  if (NOT Vulkan_FOUND)
  	message(FATAL_ERROR "Could not find Vulkan library!")
  else()
  	message(STATUS "Using vulkan lib at: ${Vulkan_LIBRARIES}")
  endif()


  # 2. Set GLFW_PATH in .env.cmake to target specific glfw
  if (DEFINED GLFW_PATH)
    message(STATUS "Using GLFW path specified in .env")
    set(GLFW_INCLUDE_DIRS "${GLFW_PATH}/include")
    if (MSVC)
      set(GLFW_LIB "${GLFW_PATH}/lib-vc2019") # 2.1 Update lib-vc2019 to use same version as your visual studio
    elseif (CMAKE_GENERATOR STREQUAL "MinGW Makefiles")
      message(STATUS "USING MINGW")
      set(GLFW_LIB "${GLFW_PATH}/lib-mingw-w64") # 2.1 make sure matches glfw mingw subdirectory
    endif()
  else()
    find_package(glfw3 3.3 REQUIRED)
    set(GLFW_LIB glfw)
    message(STATUS "Found GLFW")
  endif()
  if (NOT GLFW_LIB)
  	message(FATAL_ERROR "Could not find glfw library!")
  else()
  	message(STATUS "Using glfw lib at: ${GLFW_LIB}")
  endif()
endif()

# GLM (header only) is needed by the shared code: GLM_PATH from .env.cmake or a system install.
if (NOT DEFINED GLM_PATH)
  find_path(GLM_INCLUDE_DIR glm/glm.hpp)
  if (NOT GLM_INCLUDE_DIR)
    message(FATAL_ERROR "GLM not found: install it (e.g. libglm-dev) or set GLM_PATH in .env.cmake")
  endif()
  set(GLM_PATH ${GLM_INCLUDE_DIR})
endif()

include_directories(external)

# If TINYOBJ_PATH not specified in .env.cmake, try fetching from git repo
if (NOT TINYOBJ_PATH)
  message(STATUS "TINYOBJ_PATH not specified in .env.cmake, using external/tinyobjloader")
  set(TINYOBJ_PATH external/tinyobjloader)
endif()

# ENet (external/enet, MIT): reliable UDP networking, used by the client and the server.
file(GLOB ENET_SOURCES ${PROJECT_SOURCE_DIR}/external/enet/*.c)
add_library(enet STATIC ${ENET_SOURCES})
target_include_directories(enet PUBLIC ${PROJECT_SOURCE_DIR}/external/enet/include)
if (WIN32)
  target_link_libraries(enet PUBLIC ws2_32 winmm)
endif()

# Code without Vulkan or GLFW (scene, simulation, game rules, terrain, network protocol), shared by the
# client and the headless server.
file(GLOB_RECURSE SHARED_SOURCES
  ${PROJECT_SOURCE_DIR}/src/Scene/*.cpp
  ${PROJECT_SOURCE_DIR}/src/Simulation/*.cpp
  ${PROJECT_SOURCE_DIR}/src/Game/*.cpp
  ${PROJECT_SOURCE_DIR}/src/Terrain/*.cpp
  ${PROJECT_SOURCE_DIR}/src/Net/*.cpp)
add_library(HiiliShared STATIC ${SHARED_SOURCES})
target_compile_features(HiiliShared PUBLIC cxx_std_17)
# (Net::gameVersion: what a server tells a client it is, ServerVersion. Only protocol.cpp needs it.)
set_property(SOURCE ${PROJECT_SOURCE_DIR}/src/Net/protocol.cpp APPEND PROPERTY COMPILE_DEFINITIONS HIILI_VERSION="${PROJECT_VERSION}")
# GCC 10.3 at -O3 vectorized the random engine's state refill (std::mt19937, inlined into Flock::breed) so that it wrote past
# the engine and the next draw read far out of bounds: a crash at dawn when the refill fell in the breeding. The animals'
# file goes without loop vectorization (a handful of small loops lose it): nothing narrower cured it.
if (CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  set_source_files_properties(${PROJECT_SOURCE_DIR}/src/Game/chickens.cpp PROPERTIES COMPILE_OPTIONS "-fno-tree-loop-vectorize")
endif()
target_include_directories(HiiliShared PUBLIC ${PROJECT_SOURCE_DIR}/src)
if (DEFINED GLM_PATH)
  target_include_directories(HiiliShared PUBLIC ${GLM_PATH})
endif()
# Monocypher: the wallet's encryption, and what seals a login (Net/sealed.cpp).
add_library(monocypher STATIC external/monocypher/monocypher.c)
target_include_directories(monocypher PUBLIC ${PROJECT_SOURCE_DIR}/external/monocypher)
target_link_libraries(HiiliShared PUBLIC enet monocypher)
if (WIN32)
  # Net/http.cpp, Net/sealed.cpp
  target_link_libraries(HiiliShared PUBLIC winhttp bcrypt)
endif()

# Hoosat code: the client's wallet signs with it; the server only checks parcel payments with it (hashes, addresses,
# Schnorr signature verification). The server never holds a key or any KAS.
set(SECP256K1_DISABLE_SHARED ON CACHE BOOL "" FORCE)
set(SECP256K1_INSTALL OFF CACHE BOOL "" FORCE)
set(SECP256K1_BUILD_BENCHMARK OFF CACHE BOOL "" FORCE)
set(SECP256K1_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(SECP256K1_BUILD_EXHAUSTIVE_TESTS OFF CACHE BOOL "" FORCE)
set(SECP256K1_BUILD_CTIME_TESTS OFF CACHE BOOL "" FORCE)
set(SECP256K1_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SECP256K1_ENABLE_MODULE_ECDH OFF CACHE BOOL "" FORCE)
set(SECP256K1_ENABLE_MODULE_RECOVERY OFF CACHE BOOL "" FORCE)
set(SECP256K1_ENABLE_MODULE_MUSIG OFF CACHE BOOL "" FORCE)
set(SECP256K1_ENABLE_MODULE_ELLSWIFT OFF CACHE BOOL "" FORCE)
set(SECP256K1_ENABLE_MODULE_EXTRAKEYS ON CACHE BOOL "" FORCE)
set(SECP256K1_ENABLE_MODULE_SCHNORRSIG ON CACHE BOOL "" FORCE)
add_subdirectory(external/secp256k1)

add_library(kas_vendor STATIC
  external/blake3/blake3.c
  external/blake3/blake3_portable.c
  external/blake3/blake3_dispatch_portable.c
  external/argon2/src/argon2.c
  external/argon2/src/core.c
  external/argon2/src/encoding.c
  external/argon2/src/thread.c
  external/argon2/src/blake2/blake2b.c
  external/argon2/src/ref.c)
target_include_directories(kas_vendor PUBLIC
  ${PROJECT_SOURCE_DIR}/external/blake3
  ${PROJECT_SOURCE_DIR}/external/monocypher
  ${PROJECT_SOURCE_DIR}/external/argon2/include)
target_link_libraries(kas_vendor PUBLIC monocypher)
target_include_directories(kas_vendor PRIVATE
  ${PROJECT_SOURCE_DIR}/external/argon2/src)
target_compile_definitions(kas_vendor PUBLIC ARGON2_NO_THREADS)

# Headless server (with the few wallet files that check parcel payments, see Server/parcelledger.hpp).
file(GLOB SERVER_SOURCES ${PROJECT_SOURCE_DIR}/src/Server/*.cpp)
add_executable(HiiliServer ${SERVER_SOURCES}
  ${PROJECT_SOURCE_DIR}/src/Wallet/hash.cpp
  ${PROJECT_SOURCE_DIR}/src/Wallet/coding.cpp
  ${PROJECT_SOURCE_DIR}/src/Wallet/parcelpay.cpp)
# MinGW PE/COFF has a low section limit. The Server sources (especially server.cpp)
# generate enormous numbers of template instantiations and hit it, producing
# "undefined reference to std::__relocate_a_..." + "relocation truncated to fit: IMAGE_REL_AMD64_ADDR32NB".
if (CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND WIN32)
  target_compile_options(HiiliServer PRIVATE -Wa,-mbig-obj)
endif()
target_include_directories(HiiliServer PRIVATE
  ${PROJECT_SOURCE_DIR}/external/blake3
  ${PROJECT_SOURCE_DIR}/external/secp256k1/include)
target_link_libraries(HiiliServer HiiliShared kas_vendor secp256k1)
if (WIN32)
  target_link_libraries(HiiliServer bcrypt winhttp)
else()
  set(THREADS_PREFER_PTHREAD_FLAG ON)
  find_package(Threads REQUIRED)
  target_link_libraries(HiiliServer Threads::Threads)
endif()

# Load test: many headless players (real network clients) against a running server. No Vulkan or GLFW,
# so it builds on a server machine too. See tools/loadtest.cpp.
add_executable(hiili_loadtest tools/loadtest.cpp)
target_link_libraries(hiili_loadtest HiiliShared)
if (WIN32)
  target_link_libraries(hiili_loadtest winmm)
else()
  target_link_libraries(hiili_loadtest Threads::Threads)
endif()

# Beast probe: where /tp takes a player to each beast's hotspot, and whether its herd comes there. See tools/beastprobe.cpp.
add_executable(hiili_beastprobe tools/beastprobe.cpp)
target_link_libraries(hiili_beastprobe HiiliShared)

# Defend probe: a tagged animal that fights goes for its leader's foe (a led griffin; not a chicken, not one that stays).
# See tools/defendprobe.cpp.
add_executable(hiili_defendprobe tools/defendprobe.cpp)
target_link_libraries(hiili_defendprobe HiiliShared)

# People probe: the wandering traders and the villagers in the flock (they come, keep to their walks, fight or run, die and
# come again). See tools/peopleprobe.cpp.
add_executable(hiili_peopleprobe tools/peopleprobe.cpp)
target_link_libraries(hiili_peopleprobe HiiliShared)

# Christmas probe: the calendar, Santa's presents and hat, the grottoes, the elves' way to Santa, them in the flock, and the
# wire. See tools/christmasprobe.cpp.
add_executable(hiili_christmasprobe tools/christmasprobe.cpp)
target_link_libraries(hiili_christmasprobe HiiliShared)

# Water probe: water poured or run in from a lake, drawn without holes. See tools/waterprobe.cpp.
add_executable(hiili_waterprobe tools/waterprobe.cpp)
target_link_libraries(hiili_waterprobe HiiliShared)
# Stuck water: water in a saved world that should run on but rests. See tools/waterstuck.cpp.
add_executable(hiili_waterstuck tools/waterstuck.cpp)
target_link_libraries(hiili_waterstuck HiiliShared)
# Water view: the ground and the water round a point as a picture, no window. See tools/waterview.cpp.
add_executable(hiili_waterview tools/waterview.cpp)
target_link_libraries(hiili_waterview HiiliShared)

# Lava probe: lava poured out oozes into a low pool, keeps its units, and is marked for the shader and lit. See tools/lavaprobe.cpp.
add_executable(hiili_lavaprobe tools/lavaprobe.cpp)
target_link_libraries(hiili_lavaprobe HiiliShared)

# Fire probe: a bot on a real server lights fires, watches them spread and puts them out. See tools/fireprobe.cpp.
add_executable(hiili_fireprobe tools/fireprobe.cpp)
target_link_libraries(hiili_fireprobe HiiliShared)
if(WIN32)
  target_link_libraries(hiili_fireprobe winmm)
else()
  target_link_libraries(hiili_fireprobe Threads::Threads)
endif()

# Move probe: bots on a real server roll and leap. See tools/moveprobe.cpp.
add_executable(hiili_moveprobe tools/moveprobe.cpp)
target_link_libraries(hiili_moveprobe HiiliShared)
if(WIN32)
  target_link_libraries(hiili_moveprobe winmm)
else()
  target_link_libraries(hiili_moveprobe Threads::Threads)
endif()

# Sky islands with no window: where they are, their voxels, surfaces and trees, and pictures of one. See tools/skyprobe.cpp.
add_executable(hiili_skyprobe tools/skyprobe.cpp)
target_link_libraries(hiili_skyprobe HiiliShared)
if(WIN32)
  target_link_libraries(hiili_skyprobe winmm)
else()
  target_link_libraries(hiili_skyprobe Threads::Threads)
endif()

# Storm probe: a bot on a real server brings a storm and calls lightning. See tools/stormprobe.cpp.
add_executable(hiili_stormprobe tools/stormprobe.cpp)
target_link_libraries(hiili_stormprobe HiiliShared)
if(WIN32)
  target_link_libraries(hiili_stormprobe winmm)
else()
  target_link_libraries(hiili_stormprobe Threads::Threads)
endif()

# Cluster test: two players on two servers of a cluster checking that they play one world. See tools/clustertest.cpp.
# Market stalls on a real server, with a pretend Hoosat node of its own (Game/market.hpp; see the top of the file).
add_executable(hiili_marketprobe tools/marketprobe.cpp
  ${PROJECT_SOURCE_DIR}/src/Wallet/hash.cpp
  ${PROJECT_SOURCE_DIR}/src/Wallet/aead.cpp
  ${PROJECT_SOURCE_DIR}/src/Wallet/coding.cpp
  ${PROJECT_SOURCE_DIR}/src/Wallet/chain.cpp
  ${PROJECT_SOURCE_DIR}/src/Wallet/parcelpay.cpp)
target_include_directories(hiili_marketprobe PRIVATE
  ${PROJECT_SOURCE_DIR}/external/blake3
  ${PROJECT_SOURCE_DIR}/external/monocypher
  ${PROJECT_SOURCE_DIR}/external/argon2/include
  ${PROJECT_SOURCE_DIR}/external/secp256k1/include)
target_link_libraries(hiili_marketprobe HiiliShared kas_vendor secp256k1)
if (WIN32)
  target_link_libraries(hiili_marketprobe bcrypt winhttp winmm)
else()
  target_link_libraries(hiili_marketprobe Threads::Threads)
endif()

# Friends probe: /friend, /block, /msg and /r on a real cluster of two servers. See tools/friendprobe.cpp.
add_executable(hiili_friendprobe tools/friendprobe.cpp)
target_link_libraries(hiili_friendprobe HiiliShared)
if(WIN32)
  target_link_libraries(hiili_friendprobe winmm)
else()
  target_link_libraries(hiili_friendprobe Threads::Threads)
endif()

# Account deletion probe: /deleteaccount on a real cluster of two servers. See tools/deleteprobe.cpp.
add_executable(hiili_deleteprobe tools/deleteprobe.cpp)
target_link_libraries(hiili_deleteprobe HiiliShared)
if(WIN32)
  target_link_libraries(hiili_deleteprobe winmm)
else()
  target_link_libraries(hiili_deleteprobe Threads::Threads)
endif()

# Moderation probe: the chat filter, /mute, /report and /reports on a real server. See tools/modprobe.cpp.
add_executable(hiili_modprobe tools/modprobe.cpp)
target_link_libraries(hiili_modprobe HiiliShared)
if(WIN32)
  target_link_libraries(hiili_modprobe winmm)
else()
  target_link_libraries(hiili_modprobe Threads::Threads)
endif()

# First steps probe: a new account plays the whole first steps chain on a real server, and another skips it. See
# tools/firststepsprobe.cpp.
add_executable(hiili_firststepsprobe tools/firststepsprobe.cpp)
target_link_libraries(hiili_firststepsprobe HiiliShared)
if(WIN32)
  target_link_libraries(hiili_firststepsprobe winmm)
else()
  target_link_libraries(hiili_firststepsprobe Threads::Threads)
endif()

# Hints probe: new accounts meet another player outside the parcels, deep water, lava and the night, log in again, and step
# off a parcel; each one-time hint must come once. See tools/hintsprobe.cpp.
add_executable(hiili_hintsprobe tools/hintsprobe.cpp)
target_link_libraries(hiili_hintsprobe HiiliShared)
if(WIN32)
  target_link_libraries(hiili_hintsprobe winmm)
else()
  target_link_libraries(hiili_hintsprobe Threads::Threads)
endif()

# Pet map probe: an admin's tagged animals as the world map is told of them: a bred cow, still told from 2 km away, a ridden
# mount left out, and told again after its rider logged out in the air. See tools/petmapprobe.cpp.
add_executable(hiili_petmapprobe tools/petmapprobe.cpp)
target_link_libraries(hiili_petmapprobe HiiliShared)
if(WIN32)
  target_link_libraries(hiili_petmapprobe winmm)
else()
  target_link_libraries(hiili_petmapprobe Threads::Threads)
endif()

# Far view probe: what players changed far off (Net::FarEdits) from a real server. See tools/farprobe.cpp.
add_executable(hiili_farprobe tools/farprobe.cpp)
target_link_libraries(hiili_farprobe HiiliShared)
if(WIN32)
  target_link_libraries(hiili_farprobe winmm)
else()
  target_link_libraries(hiili_farprobe Threads::Threads)
endif()

# New-player protection probe: new accounts strike each other and an admin, one gives the protection up, two reach the levels
# that end it; whose blows land must follow. See tools/protectprobe.cpp.
add_executable(hiili_protectprobe tools/protectprobe.cpp)
target_link_libraries(hiili_protectprobe HiiliShared)
if(WIN32)
  target_link_libraries(hiili_protectprobe winmm)
else()
  target_link_libraries(hiili_protectprobe Threads::Threads)
endif()

add_executable(hiili_dyeprobe tools/dyeprobe.cpp)
target_link_libraries(hiili_dyeprobe HiiliShared)
if (WIN32)
  target_link_libraries(hiili_dyeprobe winmm)
else()
  target_link_libraries(hiili_dyeprobe Threads::Threads)
endif()

# Boat probe: the skiff, the sloop and the longship made round a rowing boat and taken apart again, the snapshot's boat byte,
# the wind and how fast each boat goes, with no server and no window. See tools/boatprobe.cpp.
add_executable(hiili_boatprobe tools/boatprobe.cpp)
target_link_libraries(hiili_boatprobe HiiliShared)
if (WIN32)
  target_link_libraries(hiili_boatprobe winmm)
else()
  target_link_libraries(hiili_boatprobe Threads::Threads)
endif()

# Sculpt probe: the chisel's brush shapes, mirroring, strokes (add, carve, paint, smooth), conservation and undo, with no
# server and no window. See tools/sculptprobe.cpp.
add_executable(hiili_sculptprobe tools/sculptprobe.cpp)
target_link_libraries(hiili_sculptprobe HiiliShared)
if (WIN32)
  target_link_libraries(hiili_sculptprobe winmm)
else()
  target_link_libraries(hiili_sculptprobe Threads::Threads)
endif()

# Continuum probe: the Continuum conformance kit (tools/continuum: hash, roll, world-validate) and the pond, a world from
# another game, laid out and put down as Hiili pieces. No server, no network. See tools/continuumprobe.cpp.
add_executable(hiili_continuumprobe tools/continuumprobe.cpp)
target_link_libraries(hiili_continuumprobe HiiliShared)

# Shared place probe: Ed25519 and the signed envelopes of the shared place's line to a relay, against the conformance kit,
# no server and no network. See tools/sharedplaceprobe.cpp.
add_executable(hiili_sharedplaceprobe tools/sharedplaceprobe.cpp src/Server/continuumbridge.cpp src/Wallet/hash.cpp)
target_link_libraries(hiili_sharedplaceprobe HiiliShared kas_vendor)

# Update probe: the update check's version order and manifest reading (Net/updatecheck.hpp); --live fetches the published
# manifest. See tools/updateprobe.cpp and docs/cra/update-manifest.md.
add_executable(hiili_updateprobe tools/updateprobe.cpp)
target_link_libraries(hiili_updateprobe HiiliShared)

# The chisel away from a sculpting table (Sculpt::FreeChiselLevel) on a real server. See tools/chiselprobe.cpp.
add_executable(hiili_chiselprobe tools/chiselprobe.cpp)
target_link_libraries(hiili_chiselprobe HiiliShared)
if (WIN32)
  target_link_libraries(hiili_chiselprobe winmm)
else()
  target_link_libraries(hiili_chiselprobe Threads::Threads)
endif()

add_executable(hiili_logintest tools/logintest.cpp)
target_link_libraries(hiili_logintest HiiliShared)
if(WIN32)
  target_link_libraries(hiili_logintest winmm)
else()
  target_link_libraries(hiili_logintest Threads::Threads)
endif()

add_executable(hiili_clustertest tools/clustertest.cpp)
target_link_libraries(hiili_clustertest HiiliShared)
if(WIN32)
  target_link_libraries(hiili_clustertest winmm)
else()
  target_link_libraries(hiili_clustertest Threads::Threads)
endif()

# Fuzzing the network message decoders (tools/fuzz/protocolfuzz.cpp; docs/cra/risk-assessment.md, A1). Its own build
# directory, as the decoders are compiled again here with coverage and the sanitizers:
#   cmake -S . -B build-fuzz -DHIILI_FUZZ=ON -DHIILI_BUILD_CLIENT=OFF && cmake --build build-fuzz --target hiili_protocolfuzz
# With clang it is a libFuzzer target under AddressSanitizer and UBSan; with GCC (MinGW) it has a small coverage guided
# fuzzer of its own (tools/fuzz/fuzzdriver.cpp) and UBSan that traps, and the standard library's checked containers.
option(HIILI_FUZZ "Build hiili_protocolfuzz, the network message decoders' fuzzer" OFF)
if (HIILI_FUZZ)
  set(FUZZ_SOURCES
    tools/fuzz/protocolfuzz.cpp
    src/Net/protocol.cpp
    src/Net/mapprotocol.cpp
    src/Net/parcelprotocol.cpp
    src/Net/faredits.cpp
    src/Net/sealed.cpp
    src/Server/cluster.cpp)
  # (The instrumented copies in a library of their own: HiiliShared's are left as they are. The program's come first in
  # the link, so HiiliShared's protocol objects are not taken.)
  add_library(hiili_fuzz_objects OBJECT ${FUZZ_SOURCES})
  target_link_libraries(hiili_fuzz_objects PUBLIC HiiliShared)
  target_compile_definitions(hiili_fuzz_objects PRIVATE _GLIBCXX_ASSERTIONS)
  if (CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(hiili_fuzz_objects PRIVATE -fsanitize=fuzzer-no-link,address,undefined -fno-sanitize-recover=undefined)
    add_executable(hiili_protocolfuzz $<TARGET_OBJECTS:hiili_fuzz_objects> src/Wallet/hash.cpp)
    target_link_options(hiili_protocolfuzz PRIVATE -fsanitize=fuzzer,address,undefined)
  else()
    target_compile_options(hiili_fuzz_objects PRIVATE
      -fsanitize-coverage=trace-pc -fsanitize-coverage=trace-cmp -fsanitize=undefined -fsanitize-undefined-trap-on-error)
    add_executable(hiili_protocolfuzz $<TARGET_OBJECTS:hiili_fuzz_objects> tools/fuzz/fuzzdriver.cpp src/Wallet/hash.cpp)
  endif()
  target_include_directories(hiili_protocolfuzz PRIVATE ${PROJECT_SOURCE_DIR}/external/blake3)
  target_link_libraries(hiili_protocolfuzz HiiliShared kas_vendor)
  if (WIN32)
    target_link_libraries(hiili_protocolfuzz bcrypt)
  else()
    target_link_libraries(hiili_protocolfuzz Threads::Threads)
  endif()
endif()

if (HIILI_BUILD_CLIENT)
  # Client: everything else under src/ except the server.
  file(GLOB_RECURSE SOURCES ${PROJECT_SOURCE_DIR}/src/*.cpp)
  list(FILTER SOURCES EXCLUDE REGEX "/src/(Scene|Simulation|Game|Terrain|Net|Server)/")
  # (The price sources the server follows, for noting what a sale was worth: applicationsales.cpp.)
  list(APPEND SOURCES ${PROJECT_SOURCE_DIR}/src/Server/pricefeed.cpp)
  # (The server's pool of threads: the client makes the generated ground of an area's chunks with it, Field::setParallelRunner.)
  list(APPEND SOURCES ${PROJECT_SOURCE_DIR}/src/Server/workers.cpp)

  add_executable(${PROJECT_NAME} ${SOURCES})
  # (Client/crashlog: which build a crash report is from.)
  target_compile_definitions(${PROJECT_NAME} PRIVATE HIILI_VERSION="${PROJECT_VERSION}")

  target_compile_features(${PROJECT_NAME} PUBLIC cxx_std_17)
  target_link_libraries(${PROJECT_NAME} HiiliShared)

  # Copy texture and model assets next to the executable so it can be run from the build directory.
  # Only asset files are copied. Re-run cmake after adding new asset files.
  file(GLOB TEXTURE_ASSETS "${PROJECT_SOURCE_DIR}/textures/*.png" "${PROJECT_SOURCE_DIR}/textures/*.jpg")
  file(GLOB MODEL_ASSETS "${PROJECT_SOURCE_DIR}/models/*.obj" "${PROJECT_SOURCE_DIR}/models/*.mtl"
    "${PROJECT_SOURCE_DIR}/models/*.gltf" "${PROJECT_SOURCE_DIR}/models/*.glb" "${PROJECT_SOURCE_DIR}/models/*.bin")
  add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${PROJECT_NAME}>/textures" "$<TARGET_FILE_DIR:${PROJECT_NAME}>/models"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${TEXTURE_ASSETS} "$<TARGET_FILE_DIR:${PROJECT_NAME}>/textures"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${MODEL_ASSETS} "$<TARGET_FILE_DIR:${PROJECT_NAME}>/models"
    COMMENT "Copying textures and models to the build directory")

  set_property(TARGET ${PROJECT_NAME} PROPERTY VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/build")

  if (WIN32)
    message(STATUS "CREATING BUILD FOR WINDOWS")

    # The exe's icon in Explorer, and the window's and the taskbar's (packaging/windows/hiili.rc.in).
    enable_language(RC)
    set(HIILI_ICON_PATH "${PROJECT_SOURCE_DIR}/packaging/windows/hiili.ico")
    configure_file(${PROJECT_SOURCE_DIR}/packaging/windows/hiili.rc.in ${CMAKE_BINARY_DIR}/hiili.rc @ONLY)
    target_sources(${PROJECT_NAME} PRIVATE ${CMAKE_BINARY_DIR}/hiili.rc)

    if (USE_MINGW)
      target_include_directories(${PROJECT_NAME} PUBLIC
        ${MINGW_PATH}/include
      )
      target_link_directories(${PROJECT_NAME} PUBLIC
        ${MINGW_PATH}/lib
      )
    endif()

    target_include_directories(${PROJECT_NAME} PUBLIC
      ${PROJECT_SOURCE_DIR}/src
      ${Vulkan_INCLUDE_DIRS}
      ${TINYOBJ_PATH}
      ${PROJECT_SOURCE_DIR}/external/tinygltf
      ${GLFW_INCLUDE_DIRS}
      ${GLM_PATH}
      )

    target_link_directories(${PROJECT_NAME} PUBLIC
      ${Vulkan_LIBRARIES}
      ${GLFW_LIB}
    )

    target_link_libraries(${PROJECT_NAME} glfw3 vulkan-1 bcrypt winhttp)
  elseif (UNIX)
      message(STATUS "CREATING BUILD FOR UNIX")
      target_include_directories(${PROJECT_NAME} PUBLIC
        ${PROJECT_SOURCE_DIR}/src
        ${TINYOBJ_PATH}
        ${PROJECT_SOURCE_DIR}/external/tinygltf
      )
      target_link_libraries(${PROJECT_NAME} glfw ${Vulkan_LIBRARIES} pthread dl)
  endif()

  target_include_directories(${PROJECT_NAME} PRIVATE
    ${PROJECT_SOURCE_DIR}/external/blake3
    ${PROJECT_SOURCE_DIR}/external/monocypher
    ${PROJECT_SOURCE_DIR}/external/argon2/include
    ${PROJECT_SOURCE_DIR}/external/secp256k1/include)
  target_link_libraries(${PROJECT_NAME} kas_vendor secp256k1)

  add_executable(kas_selftest
    tools/kas_selftest.cpp
    src/Wallet/hash.cpp
    src/Wallet/aead.cpp
    src/Wallet/coding.cpp
    src/Wallet/chain.cpp
    src/Wallet/parcelpay.cpp)
  target_compile_features(kas_selftest PRIVATE cxx_std_17)
  target_include_directories(kas_selftest PRIVATE
    ${PROJECT_SOURCE_DIR}/src
    ${PROJECT_SOURCE_DIR}/external/blake3
    ${PROJECT_SOURCE_DIR}/external/monocypher
    ${PROJECT_SOURCE_DIR}/external/argon2/include
    ${PROJECT_SOURCE_DIR}/external/secp256k1/include)
  target_link_libraries(kas_selftest kas_vendor secp256k1)
  if (WIN32)
    target_link_libraries(kas_selftest bcrypt)
  endif()

  # Loads and samples a glTF file (tools/generate_demo_rig.py's models/demo_rig.gltf) through
  # Tomulo::GltfAsset alone: no Vulkan or GLFW, so it builds and runs without a GPU, the same role
  # kas_selftest plays for wallet code. See docs/adding-3d-models-and-animations.md.
  add_executable(gltf_selftest
    tools/gltf_selftest.cpp
    src/Renderer/gltfasset.cpp)
  target_compile_features(gltf_selftest PRIVATE cxx_std_17)
  target_include_directories(gltf_selftest PRIVATE
    ${PROJECT_SOURCE_DIR}/src
    ${PROJECT_SOURCE_DIR}/external/tinygltf
    ${GLM_PATH})

  # Draws the player's body to a PNG with no window (and checks its meshes): the body parts of Primitives on a software
  # rasterizer. See tools/playersheet.cpp.
  add_executable(hiili_playersheet
    tools/playersheet.cpp
    src/Renderer/primitives.cpp)
  target_include_directories(hiili_playersheet PRIVATE
    ${PROJECT_SOURCE_DIR}/src/Renderer
    ${PROJECT_SOURCE_DIR}/external
    ${GLM_PATH}
    ${GLFW_PATH}/include
    ${VULKAN_SDK_PATH}/Include)
  target_link_libraries(hiili_playersheet HiiliShared)

  # Checks the key bindings (Input/keybinds.hpp) with no window: defaults, names, hiili-keys.txt, clashes. See tools/keysprobe.cpp.
  add_executable(hiili_keysprobe tools/keysprobe.cpp src/Input/keybinds.cpp)
  target_include_directories(hiili_keysprobe PRIVATE
    ${PROJECT_SOURCE_DIR}/src
    ${GLFW_PATH}/include)
  target_compile_features(hiili_keysprobe PUBLIC cxx_std_17)

  # Draws the animals' head poses to a PNG with no window, and checks their necks. See tools/beastsheet.cpp.
  add_executable(hiili_beastsheet tools/beastsheet.cpp)
  target_include_directories(hiili_beastsheet PRIVATE
    ${PROJECT_SOURCE_DIR}/src/Client
    ${PROJECT_SOURCE_DIR}/external
    ${GLM_PATH})
  target_link_libraries(hiili_beastsheet HiiliShared)

  ############## Build SHADERS #######################

  # Find all vertex and fragment sources within shaders directory
  # taken from VBlancos vulkan tutorial
  # https://github.com/vblanco20-1/vulkan-guide/blob/all-chapters/CMakeLists.txt
  find_program(GLSL_VALIDATOR glslangValidator HINTS 
    ${Vulkan_GLSLANG_VALIDATOR_EXECUTABLE} 
    /usr/bin 
    /usr/local/bin 
    ${VULKAN_SDK_PATH}/Bin
    ${VULKAN_SDK_PATH}/Bin32
    $ENV{VULKAN_SDK}/Bin/ 
    $ENV{VULKAN_SDK}/Bin32/
  )

  # get all .vert and .frag files in shaders directory
  file(GLOB_RECURSE GLSL_SOURCE_FILES
    "${PROJECT_SOURCE_DIR}/shaders/*.frag"
    "${PROJECT_SOURCE_DIR}/shaders/*.vert"
  )

  foreach(GLSL ${GLSL_SOURCE_FILES})
    get_filename_component(FILE_NAME ${GLSL} NAME)
    set(SPIRV "${PROJECT_SOURCE_DIR}/shaders/${FILE_NAME}.spv")
    add_custom_command(
      OUTPUT ${SPIRV}
      COMMAND ${GLSL_VALIDATOR} -V ${GLSL} -o ${SPIRV}
      DEPENDS ${GLSL})
    list(APPEND SPIRV_BINARY_FILES ${SPIRV})
  endforeach(GLSL)

  add_custom_target(
      Shaders
      DEPENDS ${SPIRV_BINARY_FILES}
  )
endif()
