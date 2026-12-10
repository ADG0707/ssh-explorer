cmake_minimum_required(VERSION 3.19)
project(SshExplorer VERSION 1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()

find_package(Qt6 REQUIRED COMPONENTS Widgets Concurrent Svg)
if(UNIX AND NOT APPLE)
    find_package(Qt6 REQUIRED COMPONENTS DBus) # udisks2 access for the NTFS reader
endif()

# libssh: prefer its CMake package, fall back to pkg-config
find_package(libssh CONFIG QUIET)
if(TARGET ssh::ssh)
    set(SSH_LIB ssh::ssh)
elseif(TARGET ssh)
    set(SSH_LIB ssh)
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(LIBSSH REQUIRED IMPORTED_TARGET libssh)
    set(SSH_LIB PkgConfig::LIBSSH)
endif()

add_executable(ssh-explorer WIN32
    src/main.cpp
    src/Backend.h
    src/Backend.cpp
    src/LocalBackend.h
    src/LocalBackend.cpp
    src/SftpBackend.h
    src/SftpBackend.cpp
    src/SshConfig.h
    src/SshConfig.cpp
    src/ExplorerPane.h
    src/ExplorerPane.cpp
    src/ConnectDialog.h
    src/ConnectDialog.cpp
    src/MainWindow.h
    src/MainWindow.cpp
    src/Util.h
    src/Theme.h
    src/Theme.cpp
    src/Breadcrumb.h
    src/Breadcrumb.cpp
    src/Settings.h
    src/Settings.cpp
    src/SettingsDialog.h
    src/SettingsDialog.cpp
    src/Drives.h
    src/Drives.cpp
    src/NtfsBackend.h
    src/NtfsBackend.cpp
    src/Recent.h
    src/Recent.cpp
    src/TarStream.h
    src/TarStream.cpp
)

target_link_libraries(ssh-explorer PRIVATE Qt6::Widgets Qt6::Concurrent Qt6::Svg ${SSH_LIB})
if(WIN32)
    target_sources(ssh-explorer PRIVATE icons/ssh-explorer.rc) # .exe icon + version info
endif()
if(UNIX AND NOT APPLE)
    target_link_libraries(ssh-explorer PRIVATE Qt6::DBus)
endif()

if(MSVC)
    target_compile_options(ssh-explorer PRIVATE /W3 /utf-8)
else()
    # sftp_async_read_* is deprecated in libssh 0.11 but still works on 0.10 and 0.11
    target_compile_options(ssh-explorer PRIVATE -Wall -Wextra -Wno-deprecated-declarations)
endif()

include(GNUInstallDirs)
install(TARGETS ssh-explorer RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
if(UNIX AND NOT APPLE)
    install(FILES ssh-explorer.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
    install(FILES icons/ssh-explorer.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
endif()
