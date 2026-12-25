cmake_minimum_required(VERSION 3.22)
project(lerp-viewer VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(LerpKit 1.0 REQUIRED)
find_package(Qt6 REQUIRED COMPONENTS Core Gui DBus)
find_package(PkgConfig REQUIRED)

pkg_check_modules(GLYCIN REQUIRED IMPORTED_TARGET glycin-2)
pkg_check_modules(EXIV2 QUIET IMPORTED_TARGET exiv2)

lerpkit_add_app(view
  APP_SOURCE src/ViewerApp.cpp
  CORE_SOURCES
    core/ImageCore.cpp
    core/PhotoLibrary.cpp
    src/GlycinDecoder.cpp
  INCLUDES
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/core"
  DESKTOP_FILES desktop/org.lerp.ImageViewer.desktop
)

set(LERP_VIEWER_UI_SOURCES
  src/ImageDecodePipeline.cpp
  src/PhotoStageCanvas.cpp
  src/ViewerGallery.cpp
  src/ViewerInspector.cpp
)
target_sources(lerpkit-view PRIVATE ${LERP_VIEWER_UI_SOURCES})
if(TARGET lerp-view-compiled)
  target_sources(lerp-view-compiled PRIVATE ${LERP_VIEWER_UI_SOURCES})
endif()

target_compile_options(lerp-core-view PRIVATE -Wall -Wextra)
target_link_libraries(lerp-core-view PUBLIC
  PkgConfig::GLYCIN
  Qt6::Core
  Qt6::Gui
  Qt6::DBus
  pthread
  dl
  m
)

if(EXIV2_FOUND)
  target_link_libraries(lerp-core-view PUBLIC PkgConfig::EXIV2)
  target_compile_definitions(lerp-core-view PUBLIC LERP_VIEWER_HAS_EXIV2=1)
endif()

option(LERP_VIEWER_BUILD_TESTS "Build ImageCore unit tests" ON)
if(LERP_VIEWER_BUILD_TESTS)
  enable_testing()
  add_executable(tst_image_core tests/image_core_test.cpp)
  target_link_libraries(tst_image_core PRIVATE lerp-core-view PkgConfig::GLYCIN)
  target_compile_options(tst_image_core PRIVATE -Wall -Wextra -O2)
  add_test(NAME image_core COMMAND tst_image_core)
endif()
