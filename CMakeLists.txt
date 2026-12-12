cmake_minimum_required(VERSION 3.21)
project(tape LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Gui Network Qml Quick QuickControls2 DBus Multimedia Test)

# Everything but main.cpp, shared by the app and the tests, so each source
# compiles once and a new file in src/ needs no line here.
file(GLOB tape_sources CONFIGURE_DEPENDS src/*.cpp src/*.h)
list(REMOVE_ITEM tape_sources ${CMAKE_SOURCE_DIR}/src/main.cpp)
add_library(tape_core STATIC ${tape_sources})
target_include_directories(tape_core PUBLIC src)
target_link_libraries(tape_core PUBLIC
  Qt6::Core Qt6::Gui Qt6::Network Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::DBus Qt6::Multimedia)
target_compile_options(tape_core PUBLIC -Wall -Wextra)
# The waveform view is a QML type in the Tape module, so qmllint knows it too
# (`qmllint -I build`).
qt_add_qml_module(tape_core URI Tape VERSION 1.0 NO_PLUGIN OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/Tape)

add_executable(tape src/main.cpp src/resources.qrc)
target_link_libraries(tape PRIVATE tape_core)

# The tests load the real Main.qml, so they carry the resources too.
enable_testing()
add_executable(tape_tests tests/tape_tests.cpp src/resources.qrc)
target_link_libraries(tape_tests PRIVATE tape_core Qt6::Test)
add_test(NAME tape_tests COMMAND tape_tests)
set_tests_properties(tape_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# The engine without a window: edit list, reader, export, decoding.
add_executable(core_tests tests/core_tests.cpp)
target_link_libraries(core_tests PRIVATE tape_core Qt6::Test)
add_test(NAME core_tests COMMAND core_tests)
set_tests_properties(core_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# `cmake --install build --prefix ~/.local` puts the app in the launcher
# before it is packaged; a package installs the same files under /usr.
include(GNUInstallDirs)
install(TARGETS tape RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES share/tape.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES share/tape.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/tape)

# The command line, run with no display the way an agent runs it.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME cli_tests COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/test_cli.py $<TARGET_FILE:tape>)
