# clang cross-compiling for 32-bit big-endian PowerPC, objects only (the pipeline check, no devkitPro needed).
# Headers: SDK_INC (libogc and newlib) from -DSDK_INC=... or the environment.
set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR powerpc)
set(CMAKE_C_COMPILER clang)
set(CMAKE_C_COMPILER_TARGET powerpc-unknown-eabi)
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
set(CMAKE_NM llvm-nm)
set(CMAKE_OBJCOPY llvm-objcopy)
set(WII_CLANG_CHECK ON CACHE BOOL "")
set(CMAKE_C_FLAGS_INIT "-ffreestanding -fno-pic")
if(DEFINED ENV{SDK_INC})
    string(APPEND CMAKE_C_FLAGS_INIT " -I$ENV{SDK_INC}/libogc-include -I$ENV{SDK_INC}/newlib-include")
endif()
