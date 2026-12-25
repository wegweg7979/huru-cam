cmake_minimum_required(VERSION 3.21)
project(huru-cam VERSION 0.1.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# Deliberately NOT Qt Multimedia: on Fedora it comes from a -devel package the
# image does not carry, and its ffmpeg backend will not let the app choose the
# RTSP transport. Cameras are decoded by ffmpeg child processes instead
# (CameraStream), so the only build needs are Qt base, declarative and controls.
find_package(Qt6 REQUIRED COMPONENTS Core Gui Qml Quick QuickControls2)

# Qt Test is only needed to build the tests; a plain release build should not
# have to install it.
option(HURUCAM_BUILD_TESTS "Build the test suite" ON)
if(HURUCAM_BUILD_TESTS)
  find_package(Qt6 REQUIRED COMPONENTS Test)
endif()

# Everything but main.cpp goes into a static library, so the tests link the same
# code the window runs.
file(GLOB hurucam_sources CONFIGURE_DEPENDS src/*.cpp src/*.h)
list(REMOVE_ITEM hurucam_sources ${CMAKE_SOURCE_DIR}/src/main.cpp)
add_library(hurucam_core STATIC ${hurucam_sources})
target_include_directories(hurucam_core PUBLIC src)
target_link_libraries(hurucam_core PUBLIC
  Qt6::Core Qt6::Gui Qt6::Qml Qt6::Quick Qt6::QuickControls2)
target_compile_options(hurucam_core PUBLIC -Wall -Wextra)

qt_add_executable(huru-cam src/main.cpp)
target_link_libraries(huru-cam PRIVATE hurucam_core)
# The one version string: project(VERSION) above. main.cpp's --version and
# the QML appVersion both come from this instead of a second literal to drift.
target_compile_definitions(huru-cam PRIVATE HURUCAM_VERSION="${PROJECT_VERSION}")

set(hurucam_qml_files
  Main.qml
  CameraTile.qml
  CamerasPane.qml
  HelpOverlay.qml
  PaneButton.qml)

set(hurucam_qml_sources "")
foreach(qml IN LISTS hurucam_qml_files)
  # The files sit at the module root, so relative references between them keep
  # resolving and loadFromModule finds them by name.
  set_source_files_properties(src/${qml} PROPERTIES QT_RESOURCE_ALIAS ${qml})
  list(APPEND hurucam_qml_sources src/${qml})
endforeach()

# QML is compiled at build time (qmlcachegen). OUTPUT_DIRECTORY is not left at its
# default: the module's default directory is <build>/huru-cam, which is also where
# the executable has to land -- a collision that fails the link.
qt_add_qml_module(huru-cam
  URI HuruCam
  VERSION 1.0
  RESOURCE_PREFIX /qt/qml
  OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/qml/HuruCam
  QML_FILES ${hurucam_qml_sources})

if(HURUCAM_BUILD_TESTS)
  enable_testing()
  add_executable(huru-cam_tests tests/huru-cam_tests.cpp)
  target_link_libraries(huru-cam_tests PRIVATE hurucam_core Qt6::Test)
  add_test(NAME huru-cam_tests COMMAND huru-cam_tests)
  set_tests_properties(huru-cam_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)
endif()

include(GNUInstallDirs)
install(TARGETS huru-cam RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES pkgbuild/huru-cam.desktop
        DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES pkgbuild/huru-cam.svg
        DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
