set(VCPKG_TARGET_ARCHITECTURE arm64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_CMAKE_SYSTEM_NAME Android)
set(VCPKG_CMAKE_SYSTEM_VERSION 26)
set(VCPKG_MAKE_BUILD_TRIPLET "--host=aarch64-linux-android")
set(VCPKG_CMAKE_CONFIGURE_OPTIONS
    -DANDROID_ABI=arm64-v8a
    -DANDROID_PLATFORM=android-26
    -DCMAKE_ANDROID_NDK=C:/Users/xiaoxuan/AppData/Local/Android/Sdk/ndk/27.0.12077973
    -DANDROID_NDK=C:/Users/xiaoxuan/AppData/Local/Android/Sdk/ndk/27.0.12077973
)
