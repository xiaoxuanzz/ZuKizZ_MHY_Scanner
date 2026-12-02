cmake_minimum_required(VERSION 3.26)
project(ZuKizZ_MHY_Scanner
	VERSION 1.0.8
	LANGUAGES CXX
)

set(CMAKE_AUTOUIC ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

# Detect Android
if(ANDROID)
	set(IS_ANDROID TRUE)
else()
	set(IS_ANDROID FALSE)
endif()

if(IS_ANDROID)
	set(CMAKE_CXX_STANDARD 20)
else()
	set(CMAKE_CXX_STANDARD 23)
endif()
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(UNIT_TESTS "Unit Tests" OFF)
option(DEV "DEV" OFF)

add_definitions(-DZuKizZ_MHY_Scanner_VERSION="${PROJECT_VERSION}")

if(MSVC)
	set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
	add_compile_options($<$<NOT:$<CONFIG:Release>>:/Zi> /sdl /arch:AVX2 /utf-8)
	if(CMAKE_BUILD_TYPE STREQUAL "Release")
		add_link_options(/OPT:REF,ICF,LBR)
	endif()
endif()

if(IS_ANDROID)
	# Android: use vcpkg static libs
	set(ANDROID_VCPKG_ROOT "E:/vcpkg" CACHE PATH "vcpkg root")
	set(VCPKG_ANDROID_DIR "${ANDROID_VCPKG_ROOT}/installed/arm64-android")
	list(APPEND CMAKE_PREFIX_PATH "${VCPKG_ANDROID_DIR}")
	# Override find root path so find_package can search vcpkg dirs
	set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE BOTH)
	set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY BOTH)
	set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE BOTH)
	link_directories("${VCPKG_ANDROID_DIR}/lib")
	include_directories("${VCPKG_ANDROID_DIR}/include")
	include_directories("${VCPKG_ANDROID_DIR}/include/opencv4")
	# Explicit package dirs (bypass find root path filtering)
	set(nlohmann_json_DIR "${VCPKG_ANDROID_DIR}/share/nlohmann_json")
	set(cpr_DIR "${VCPKG_ANDROID_DIR}/share/cpr")
	set(OpenCV_DIR "${VCPKG_ANDROID_DIR}/share/opencv4")
	set(OpenSSL_DIR "${VCPKG_ANDROID_DIR}/share/openssl")
	set(OPENSSL_ROOT_DIR "${VCPKG_ANDROID_DIR}")
	set(OPENSSL_INCLUDE_DIR "${VCPKG_ANDROID_DIR}/include")
	set(OPENSSL_CRYPTO_LIBRARY "${VCPKG_ANDROID_DIR}/lib/libcrypto.a")
	set(OPENSSL_SSL_LIBRARY "${VCPKG_ANDROID_DIR}/lib/libssl.a")
	set(CURL_DIR "${VCPKG_ANDROID_DIR}/share/curl")
	# Host protoc (for cross-compile protobuf codegen)
	set(Protobuf_PROTOC_EXECUTABLE "${ANDROID_VCPKG_ROOT}/installed/x64-windows/tools/protobuf/protoc.exe")
	set(Protobuf_INCLUDE_DIR "${VCPKG_ANDROID_DIR}/include")
	set(Protobuf_LIBRARY "${VCPKG_ANDROID_DIR}/lib/libprotobuf.a")
else()
	include(cmake/install_ffmpeg.cmake)
endif()

include(cmake/build_QR-Code-generator.cmake)

find_package(nlohmann_json CONFIG REQUIRED)

if(NOT IS_ANDROID)
	find_package(unofficial-webview2 CONFIG REQUIRED)
endif()

find_package(cpr CONFIG REQUIRED)
if(NOT IS_ANDROID)
	# cpr 之下是 libcurl；这里显式 find_package 以保证链接到同一个 curl 目标
	find_package(CURL CONFIG REQUIRED)
endif()

if(IS_ANDROID)
	find_package(OpenCV REQUIRED)
else()
	find_package(OpenCV REQUIRED opencv_world)
endif()
include_directories(${OpenCV_INCLUDE_DIRS})

set(OPENSSL_USE_STATIC_LIBS TRUE)
find_package(OpenSSL REQUIRED)

find_package(Qt6 COMPONENTS Widgets REQUIRED)

include_directories(${CMAKE_SOURCE_DIR}/3rdparty/boost)

if(NOT DEV)
	add_definitions(-DTESTSPEED)
	add_definitions(-DSHOW)
endif()

include_directories(src/Core)
include_directories(src/UI)

set(SCANNER_SOURCES
	"${CMAKE_SOURCE_DIR}/src/Resources/MHY_Scanner.qrc"
	"${CMAKE_SOURCE_DIR}/src/UI/main.cpp"
	"${CMAKE_SOURCE_DIR}/src/UI/QRCodeForStream.cpp"
	"${CMAKE_SOURCE_DIR}/src/UI/QRCodeForStream.h"
	"${CMAKE_SOURCE_DIR}/src/UI/QRCodeForScreen.cpp"
	"${CMAKE_SOURCE_DIR}/src/UI/QRCodeForScreen.h"
	"${CMAKE_SOURCE_DIR}/src/UI/WindowAbout.cpp"
	"${CMAKE_SOURCE_DIR}/src/UI/WindowAbout.h"
	"${CMAKE_SOURCE_DIR}/src/UI/WindowMain.cpp"
	"${CMAKE_SOURCE_DIR}/src/UI/WindowMain.h"
	"${CMAKE_SOURCE_DIR}/src/UI/WindowLogin.h"
	"${CMAKE_SOURCE_DIR}/src/UI/WindowLogin.cpp"
	"${CMAKE_SOURCE_DIR}/src/UI/WindowGeeTest.h"
	"${CMAKE_SOURCE_DIR}/src/UI/WindowGeeTest.cpp"
	"${CMAKE_SOURCE_DIR}/src/Core/CryptoKit.cpp"
	"${CMAKE_SOURCE_DIR}/src/Core/CryptoKit.h"
	"${CMAKE_SOURCE_DIR}/src/Core/LiveStreamLink.cpp"
	"${CMAKE_SOURCE_DIR}/src/Core/LiveStreamLink.h"
	"${CMAKE_SOURCE_DIR}/src/Core/QRScanner.cpp"
	"${CMAKE_SOURCE_DIR}/src/Core/QRScanner.h"
	"${CMAKE_SOURCE_DIR}/src/Core/ScreenScan.cpp"
	"${CMAKE_SOURCE_DIR}/src/Core/ScreenScan.h"
	"${CMAKE_SOURCE_DIR}/src/Core/ConfigDate.cpp"
	"${CMAKE_SOURCE_DIR}/src/Core/ConfigDate.h"
	"${CMAKE_SOURCE_DIR}/src/Core/BSGameSDK.hpp"
	"${CMAKE_SOURCE_DIR}/src/Core/CookieParser.hpp"
	"${CMAKE_SOURCE_DIR}/src/Core/CreateUUID.hpp"
	"${CMAKE_SOURCE_DIR}/src/Core/ScannerBase.hpp"
	"${CMAKE_SOURCE_DIR}/src/Core/compile_string.hpp"
	"${CMAKE_SOURCE_DIR}/src/Core/ApiDefs.hpp"
	"${CMAKE_SOURCE_DIR}/src/Core/UrlQuery.hpp"
	"${CMAKE_SOURCE_DIR}/src/UI/AppDialog.h"
	"${CMAKE_SOURCE_DIR}/src/UI/AppDialog.cpp"
)

if(IS_ANDROID)
	list(APPEND SCANNER_SOURCES
		"${CMAKE_SOURCE_DIR}/android/src/com/zukiz/mhyscanner/NativeBridge.cpp"
		# glob / globfree 在 bionic 里是 API 28 才有的符号（NDK 的 glob.h 标了
		# __INTRODUCED_IN(28)），而本项目 minSdk 是 26。vcpkg 预编译的
		# libavformat.a（img2dec.o）引用了它们，链接期会报
		#   ld.lld: error: undefined symbol: globfree
		# 这里补一份最小实现的 shim，保持 minSdk 26 不变。
		# 必须是 .cpp：本工程 project(... LANGUAGES CXX)，.c 不会被收录。
		"${CMAKE_SOURCE_DIR}/android/studio/app/src/main/cpp/glob_shim.cpp"
	)
	qt_add_executable(${PROJECT_NAME} ${SCANNER_SOURCES})
else()
	list(APPEND SCANNER_SOURCES
		"${CMAKE_SOURCE_DIR}/src/Resources/MHY_Scanner.rc"
	)
	add_executable(${PROJECT_NAME} ${SCANNER_SOURCES})
endif()

if(NOT IS_ANDROID AND NOT DEV)
	target_link_options(${PROJECT_NAME} PRIVATE "/SUBSYSTEM:WINDOWS")
	set_target_properties(${PROJECT_NAME} PROPERTIES WIN32_EXECUTABLE TRUE)
endif()


set(PROJECT_LIBRARIES
	# Qt6
	Qt6::Core
	Qt6::Widgets

	cpr::cpr
	CURL::libcurl
	QR_Code_generator
	nlohmann_json::nlohmann_json
	${OpenCV_LIBS}
	OpenSSL::Crypto
)

if(IS_ANDROID)
	list(APPEND PROJECT_LIBRARIES
		# vcpkg Android static libs
		avcodec avformat avutil swscale swresample
		quirc
		# Android system libs
		log
		android
		EGL
		GLESv2
	)
else()
	list(APPEND PROJECT_LIBRARIES
		# windows
		Ws2_32
		wldap32
		Normaliz
		Dbghelp
		advapi32
		crypt32
		shell32
		unofficial::webview2::webview2
		${FFMPEG_LIBS}
	)
endif()

target_link_libraries(${PROJECT_NAME} PRIVATE ${PROJECT_LIBRARIES})

if(NOT IS_ANDROID)
	file(GLOB FFMPEG_DLL_FILES
		"${FFMPEG_BIN_DIR}/avcodec-*.dll"
		"${FFMPEG_BIN_DIR}/avformat-*.dll"
		"${FFMPEG_BIN_DIR}/avutil-*.dll"
		"${FFMPEG_BIN_DIR}/swscale-*.dll"
		"${FFMPEG_BIN_DIR}/swresample-*.dll"
	)

	add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
		COMMAND ${CMAKE_COMMAND} -E copy_if_different
		${FFMPEG_DLL_FILES}
		"$<TARGET_FILE_DIR:${PROJECT_NAME}>"
	)
endif()

# unit tests (Windows only)
if(UNIT_TESTS AND NOT IS_ANDROID)
	enable_testing()
	add_subdirectory(tests)
	target_link_libraries(test_core PRIVATE ${PROJECT_LIBRARIES})
	target_link_libraries(test_gui PRIVATE ${PROJECT_LIBRARIES})
	target_link_libraries(test_video PRIVATE ${PROJECT_LIBRARIES})
	target_link_libraries(test_video_hw PRIVATE ${PROJECT_LIBRARIES})
	target_link_libraries(test_streamlink PRIVATE ${PROJECT_LIBRARIES})
endif()

# install (Windows only)
if(NOT IS_ANDROID)
	set(Install_Directory "${CMAKE_INSTALL_PREFIX}/${PROJECT_NAME}_${PROJECT_VERSION}")

	install(TARGETS ${PROJECT_NAME} RUNTIME DESTINATION ${Install_Directory})

	install(FILES $<TARGET_PDB_FILE:${PROJECT_NAME}> DESTINATION ${Install_Directory})

	set(QT_DLL_FILES
		${QT6_INSTALL_PREFIX}/bin/Qt6Core.dll
		${QT6_INSTALL_PREFIX}/bin/Qt6Widgets.dll
		${QT6_INSTALL_PREFIX}/bin/Qt6Gui.dll
	)

	install(
		FILES
		${QT_DLL_FILES}
		${FFMPEG_DLL_FILES}
		DESTINATION
		${Install_Directory}
	)

	install(
		FILES
		${QT6_INSTALL_PREFIX}/plugins/platforms/qdirect2d.dll
		${QT6_INSTALL_PREFIX}/plugins/platforms/qminimal.dll
		${QT6_INSTALL_PREFIX}/plugins/platforms/qoffscreen.dll
		${QT6_INSTALL_PREFIX}/plugins/platforms/qwindows.dll
		DESTINATION
		${Install_Directory}/plugins/platforms
	)

	install(
		FILES
		${QT6_INSTALL_PREFIX}/plugins/styles/qmodernwindowsstyle.dll
		DESTINATION
		${Install_Directory}/plugins/styles
	)

	install(
		DIRECTORY
		ScanModel
		DESTINATION
		${Install_Directory}
	)
endif()
