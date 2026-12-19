# Xcode project for the Inferno app on iPhone/iPad.  Run through
# ios/build.sh, which builds the Inferno libraries first:
#   cmake -G Xcode -S ios/app -B ios/work/xcode -DCMAKE_SYSTEM_NAME=iOS \
#         -DINFERNO_XCFRAMEWORK=... -DSDL_SOURCE_DIR=... -DINFERNO_ROOT_STAGE=...
cmake_minimum_required(VERSION 3.28)	# linking an .xcframework needs 3.28

set(CMAKE_OSX_DEPLOYMENT_TARGET "15.0" CACHE STRING "")
project(InfernoIOS C OBJC)

set(INFERNO_XCFRAMEWORK "" CACHE PATH "Inferno.xcframework from ios/build.sh")
set(SDL_SOURCE_DIR "" CACHE PATH "SDL3 source tree")
set(INFERNO_ROOT_STAGE "" CACHE PATH "Inferno root to ship in the app")
set(DEVELOPMENT_TEAM "" CACHE STRING "Apple team id (Xcode > Settings > Accounts)")
set(BUNDLE_ID "io.github.inferno-sticky.inferno" CACHE STRING "bundle identifier; must be unique for a free Apple ID")
set(APP_VERSION "0.1" CACHE STRING "")

# SDL3, built by Xcode for whichever SDK (device or simulator) is chosen
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory(${SDL_SOURCE_DIR} sdl EXCLUDE_FROM_ALL)

add_executable(Inferno MACOSX_BUNDLE main-ios.c)
target_link_libraries(Inferno PRIVATE
	"${INFERNO_XCFRAMEWORK}"
	SDL3::SDL3-static
	"-framework CoreFoundation")

set_target_properties(Inferno PROPERTIES
	OUTPUT_NAME Inferno
	MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/Info.plist.in"
	MACOSX_BUNDLE_GUI_IDENTIFIER "${BUNDLE_ID}"
	MACOSX_BUNDLE_BUNDLE_NAME "Inferno"
	MACOSX_BUNDLE_BUNDLE_VERSION "${APP_VERSION}"
	MACOSX_BUNDLE_SHORT_VERSION_STRING "${APP_VERSION}"
	XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER "${BUNDLE_ID}"
	XCODE_ATTRIBUTE_DEVELOPMENT_TEAM "${DEVELOPMENT_TEAM}"
	XCODE_ATTRIBUTE_CODE_SIGN_STYLE "Automatic"
	XCODE_ATTRIBUTE_CODE_SIGN_IDENTITY "Apple Development"
	XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY "1,2"
	XCODE_ATTRIBUTE_IPHONEOS_DEPLOYMENT_TARGET "15.0"
	XCODE_ATTRIBUTE_ENABLE_USER_SCRIPT_SANDBOXING "NO"
	XCODE_ATTRIBUTE_ENABLE_BITCODE "NO"
	XCODE_ATTRIBUTE_DEAD_CODE_STRIPPING "NO"
	XCODE_GENERATE_SCHEME ON)

# the Inferno tree (dis, fonts, lib...) goes into Inferno.app/root; the app
# copies it to Documents/inferno on first launch.  Xcode signs the bundle
# after this step.
add_custom_command(TARGET Inferno POST_BUILD
	COMMAND rsync -a --delete "${INFERNO_ROOT_STAGE}/" "$<TARGET_BUNDLE_DIR:Inferno>/root/"
	COMMENT "Copying the Inferno root into the app")
