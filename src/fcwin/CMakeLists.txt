add_library(fcwin STATIC
    include/fcwin/ClipboardFiles.h
    include/fcwin/CrashDump.h
    include/fcwin/DirectoryChangeWatcher.h
    include/fcwin/ExplorerIntegration.h
    include/fcwin/FileDialogMonitor.h
    include/fcwin/FileDialogNavigator.h
    include/fcwin/JumpList.h
    include/fcwin/LanTransfer.h
    include/fcwin/FileLocks.h
    include/fcwin/FileMetadata.h
    include/fcwin/FileSecurityInfo.h
    include/fcwin/FtpProvider.h
    include/fcwin/Hash.h
    include/fcwin/IconLibrary.h
    include/fcwin/LinkCreator.h
    include/fcwin/LibrariesProvider.h
    include/fcwin/MasterPasswordStore.h
    include/fcwin/MtpProvider.h
    include/fcwin/PeInspector.h
    include/fcwin/PluginSdk.h
    include/fcwin/RegistryProvider.h
    include/fcwin/SendToItems.h
    include/fcwin/SftpProvider.h
    include/fcwin/ShellProperties.h
    include/fcwin/SmbProvider.h
    include/fcwin/ShellShortcut.h
    include/fcwin/SignatureVerifier.h
    include/fcwin/SystemMetrics.h
    include/fcwin/UsnJournal.h
    include/fcwin/VfsProvider.h
    include/fcwin/VolumeWatcher.h
    include/fcwin/WebDavProvider.h
    include/fcwin/TcPluginApi.h
    include/fcwin/DetectString.h
    include/fcwin/WcxHost.h
    include/fcwin/WdxHost.h
    include/fcwin/WfxHost.h
    include/fcwin/WfxVfsProvider.h
    include/fcwin/WinKeyHook.h
    include/fcwin/WlxHost.h
    include/fcwin/WslProvider.h
    include/fcwin/WicImage.h
    src/ClipboardFiles.cpp
    src/CrashDump.cpp
    src/DetectString.cpp
    src/DirectoryChangeWatcher.cpp
    src/ExplorerIntegration.cpp
    src/FileDialogMonitor.cpp
    src/FileDialogNavigator.cpp
    src/JumpList.cpp
    src/LanTransfer.cpp
    src/LibrariesProvider.cpp
    src/MasterPasswordStore.cpp
    src/DirectoryReader.cpp
    src/FileLocks.cpp
    src/FileMetadata.cpp
    src/FileOps.cpp
    src/FileSecurityInfo.cpp
    src/Hash.cpp
    src/IconLibrary.cpp
    src/LinkCreator.cpp
    src/PeInspector.cpp
    src/PluginSdk.cpp
    src/RegistryProvider.cpp
    src/SendToItems.cpp
    src/SftpProvider.cpp
    src/ShellActions.cpp
    src/SmbProvider.cpp
    src/ShellContextMenu.cpp
    src/ShellIcons.cpp
    src/ShellProperties.cpp
    src/ShellShortcut.cpp
    src/SignatureVerifier.cpp
    src/SystemMetrics.cpp
    src/UsnJournal.cpp
    src/VfsProvider.cpp
    src/VolumeWatcher.cpp
    src/WicImage.cpp
    src/WebDavProvider.cpp
    src/WcxHost.cpp
    src/WdxHost.cpp
    src/WfxHost.cpp
    src/WfxVfsProvider.cpp
    src/WinKeyHook.cpp
    src/WlxHost.cpp
    src/WslProvider.cpp)

# FTP/MTP provider sources land from their subagents; pick them up when present.
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/src/FtpProvider.cpp)
    target_sources(fcwin PRIVATE src/FtpProvider.cpp)
    set(FCWIN_HAVE_FTP TRUE)
endif()
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/src/MtpProvider.cpp)
    target_sources(fcwin PRIVATE src/MtpProvider.cpp)
    set(FCWIN_HAVE_MTP TRUE)
endif()

# libssh2 (vendored) with the Windows CNG crypto backend, static only.
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(BUILD_STATIC_LIBS ON CACHE BOOL "" FORCE)
set(CRYPTO_BACKEND "WinCNG" CACHE STRING "" FORCE)
add_subdirectory(../../third_party/libssh2 ${CMAKE_CURRENT_BINARY_DIR}/libssh2-build EXCLUDE_FROM_ALL)

target_include_directories(fcwin PUBLIC include)
target_link_libraries(fcwin
    PUBLIC fccore Qt6::Core Qt6::Gui
    PRIVATE shell32 ole32 oleaut32 user32 advapi32 bcrypt version wintrust crypt32 winhttp wininet ws2_32 windowscodecs rstrtmgr dbghelp dwmapi pdh)

# NetShareEnum (SmbProvider server-root share listing) lives in netapi32.
target_link_libraries(fcwin PRIVATE netapi32)

if(TARGET libssh2)
    target_link_libraries(fcwin PRIVATE libssh2)
elseif(TARGET libssh2_static)
    target_link_libraries(fcwin PRIVATE libssh2_static)
endif()

target_compile_definitions(fcwin PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE)

if(FCWIN_HAVE_FTP)
    target_compile_definitions(fcwin PRIVATE FCWIN_HAVE_FTP)
endif()
if(FCWIN_HAVE_MTP)
    target_compile_definitions(fcwin PRIVATE FCWIN_HAVE_MTP)
    target_link_libraries(fcwin PRIVATE portabledeviceguids uuid)
endif()

fc_set_project_options(fcwin)

# Q_OBJECT in DirectoryChangeWatcher.h, FileDialogMonitor.h, VolumeWatcher.h
# and WinKeyHook.h requires moc; no .ui or .qrc files.
set_target_properties(fcwin PROPERTIES AUTOMOC ON AUTOUIC OFF AUTORCC OFF)

# Managed PRIVATE precompiled header for the heavy Qt Core/Gui and STL
# headers shared by the fcwin translation units. Only external stable
# headers: no project headers and no <windows.h>/Win32/COM headers
# (windows.h in a forced PCH would be included before winsock2.h in
# LanTransfer/SftpProvider and leak Win32 macros into every TU).
# fcwin links Qt6::Core/Qt6::Gui only (no QtWidgets). Skip with
# -DFC_ENABLE_PCH=OFF.
if(FC_ENABLE_PCH)
    target_precompile_headers(fcwin PRIVATE
        # Qt Core / Gui
        <QString>
        <QStringList>
        <QByteArray>
        <QDir>
        <QFileInfo>
        <QFile>
        <QDateTime>
        <QJsonDocument>
        <QJsonObject>
        <QJsonArray>
        <QHash>
        <QSet>
        <QList>
        <QMap>
        <QVector>
        <QObject>
        <QVariant>
        <QTimeZone>
        <QUuid>
        <QImage>
        <QCoreApplication>
        # STL
        <vector>
        <memory>
        <cstdint>
        <utility>
        <expected>
        <array>
        <optional>
        <algorithm>
        <string>
        <mutex>
        <atomic>
        <limits>
    )
endif()
