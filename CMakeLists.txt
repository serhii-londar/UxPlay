cmake_minimum_required( VERSION 3.13 )

project( uxplay )

option(ENABLE_ASAN "Enable AddressSanitizer for memory debugging" OFF)


message( STATUS "Project name: " ${PROJECT_NAME} )

include(GNUInstallDirs)

set ( CMAKE_C_STANDARD 99)
set ( CMAKE_C_STANDARD_REQUIRED ON)
set ( CMAKE_C_EXTENSIONS ON)
set ( CMAKE_CXX_STANDARD 11 )
set ( CMAKE_CXX_STANDARD_REQUIRED ON)
set ( CMAKE_CXX_EXTENSIONS ON)


if (ZOOMFIX )
  message (STATUS "cmake option ZOOMFIX is no longer used (if needed, ZOOMFIX is automatically applied if X11 libraries are present)" )
endif()

if ( WIN32 )
  if ( MSVC )
    add_compile_definitions( _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS )
  endif()
  if ( DEFINED VCPKG_TARGET_TRIPLET )
    set( _VCPKG_TRIPLET "${VCPKG_TARGET_TRIPLET}" )
  elseif ( CMAKE_SYSTEM_PROCESSOR MATCHES "^(ARM64|arm64|aarch64)" )
    set( _VCPKG_TRIPLET "arm64-windows" )
  elseif ( CMAKE_SYSTEM_PROCESSOR MATCHES "^(ARM|arm)" )
    set( _VCPKG_TRIPLET "arm-windows" )
  elseif ( CMAKE_SIZEOF_VOID_P EQUAL 8 )
    set( _VCPKG_TRIPLET "x64-windows" )
  else()
    set( _VCPKG_TRIPLET "x86-windows" )
  endif()

  if ( DEFINED VCPKG_INSTALLED_DIR AND EXISTS "${VCPKG_INSTALLED_DIR}/${_VCPKG_TRIPLET}/include" )
    include_directories( "${VCPKG_INSTALLED_DIR}/${_VCPKG_TRIPLET}/include" )
    link_directories( "${VCPKG_INSTALLED_DIR}/${_VCPKG_TRIPLET}/lib" )
  elseif ( DEFINED ENV{VCPKG_ROOT} AND EXISTS "$ENV{VCPKG_ROOT}/installed/${_VCPKG_TRIPLET}/include" )
    include_directories( "$ENV{VCPKG_ROOT}/installed/${_VCPKG_TRIPLET}/include" )
    link_directories( "$ENV{VCPKG_ROOT}/installed/${_VCPKG_TRIPLET}/lib" )
  elseif ( DEFINED CMAKE_TOOLCHAIN_FILE )
    get_filename_component(_VCPKG_ROOT "${CMAKE_TOOLCHAIN_FILE}/../../../" ABSOLUTE)
    if ( EXISTS "${_VCPKG_ROOT}/installed/${_VCPKG_TRIPLET}/include" )
      include_directories( "${_VCPKG_ROOT}/installed/${_VCPKG_TRIPLET}/include" )
      link_directories( "${_VCPKG_ROOT}/installed/${_VCPKG_TRIPLET}/lib" )
    endif()
  elseif ( DEFINED ENV{USERPROFILE} AND EXISTS "$ENV{USERPROFILE}/vcpkg/installed/${_VCPKG_TRIPLET}/include" )
    include_directories( "$ENV{USERPROFILE}/vcpkg/installed/${_VCPKG_TRIPLET}/include" )
    link_directories( "$ENV{USERPROFILE}/vcpkg/installed/${_VCPKG_TRIPLET}/lib" )
  elseif ( DEFINED CMAKE_PREFIX_PATH )
    include_directories( "${CMAKE_PREFIX_PATH}/include" )
    link_directories( "${CMAKE_PREFIX_PATH}/lib" )
  endif()
endif()

if ( ( UNIX AND NOT APPLE ) OR USE_X11 )
  if ( NOT NO_X11_DEPS )
  find_package( X11  )
    if ( X11_FOUND )
      message (STATUS "Will compile using X11 Libraries  (use cmake option -DNO_X11_DEPS=ON if X11 dependence is not wanted)" )
      link_libraries( ${X11_LIBRARIES} )
      include_directories( ${X11_INCLUDE_DIR} )
    else ()
      message (STATUS "X11 libraries not found, will compile without X11 dependence" )
    endif ()
  else()
    message (STATUS "will compile without X11 dependence" )
  endif()
endif()

if( UNIX AND NOT APPLE )
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(DBUS dbus-1>=1.4.12)
  if (DBUS_FOUND )
      add_definitions(-DDBUS )
      include_directories(${DBUS_INCLUDE_DIRS})
      #FreeBSD has this Library in /usr/local/lib
      find_library (DBUS_LIBRARY NAMES dbus-1 PATHS /usr/local/lib)
      if (NOT DBUS_LIBRARY)
      	 message(FATAL_ERROR "libdbus-1 not found")
      endif()
  endif()
endif()

if( UNIX AND NOT APPLE )
  # convert AirPlay colormap 1:3:7:1 to sRGB (1:1:7:1), needed on Linux and BSD
  add_definitions( -DFULL_RANGE_RGB_FIX )
else()
  set( CMAKE_INSTALL_RPATH_USE_LINK_PATH TRUE )
  if( APPLE )
    set( CMAKE_BUILD_WITH_INSTALL_RPATH TRUE )
    set( CMAKE_INSTALL_RPATH
      "@executable_path/../Frameworks"
      "@loader_path/../Frameworks"
      "/Library/Frameworks/GStreamer.framework/Libraries"
      "/Library/Frameworks/GStreamer.framework/Versions/1.0/lib"
      "/opt/homebrew/lib"
      "/usr/local/lib"
    )
  endif()
endif()

if (USE_DNS_SD OR ( APPLE AND NOT USE_MDNS ))
  message ( STATUS "******** using Bounjour/Apple dns_sd.h for Service Discovery")
  add_definitions( -DEXTERNAL_DNS_SD )
  if ( APPLE )
    add_definitions( -DUXPLAY_HAVE_APPLE_P2P )
  endif()
  add_subdirectory( lib/dns_sd)
  if (UNIX AND NOT APPLE)
    add_definitions( -DSUPPRESS_AVAHI_COMPAT_WARNING )
  endif()	     
  if ( APPLE )	
       message ( STATUS "******** use \"cmake -DUSE_MDNS=1\" to build using UxPlay mdnsd code instead of Apple Bonjour" )	
  endif()
else() 
  message ( STATUS "******** using internal minimal mDNSResponder implementation (lib/mdnsd) for Service Discovery")
  if (NOT APPLE)
     message ( STATUS "******** use \"cmake -DUSE_DNS_SD=1\" to build with the previously-used Apple/Avahi dns-sd.h code")
  endif()
  add_subdirectory( lib/mdnsd)
endif()

add_subdirectory( lib/llhttp )
add_subdirectory( lib/playfair )
add_subdirectory( lib/fairplay_v2 )
add_subdirectory( lib )
add_subdirectory( renderers )

if  ( GST_MACOS )
     add_definitions( -DGST_MACOS )
     message ( STATUS "define GST_MACOS" )
endif()

if( APPLE )
  # -L order is link order: the official GStreamer framework must come BEFORE Homebrew, or on a Mac that has
  # both, `-lgstreamer-1.0` and friends resolve to Homebrew while the renderers link the framework's copy,
  # i.e. two GStreamer/GLib copies in one process (ScreenMirror#199).
  link_directories(
    "/Library/Frameworks/GStreamer.framework/Libraries"
    "/Library/Frameworks/GStreamer.framework/Versions/1.0/lib"
    "/opt/homebrew/lib"
    "/usr/local/lib"
  )
endif()

add_executable( uxplay uxplay.cpp )
target_link_libraries( uxplay renderers airplay gstsdp-1.0 gstvideo-1.0 gstapp-1.0 gstbase-1.0 gstreamer-1.0 gobject-2.0 glib-2.0 )
# libintl is a separate library only on macOS and Windows/MSYS2; glibc provides it in libc (-lintl fails to link on Linux)
if( APPLE OR WIN32 )
  target_link_libraries( uxplay intl )
endif()
if (DBUS_FOUND)
      target_link_libraries( uxplay ${DBUS_LIBRARY})
endif()


if (ENABLE_ASAN)
    message(STATUS ">>> FORCING SYSTEM-WIDE UNOPTIMIZED (-O0) ASAN + UBSAN SANITIZER BLOCKS <<<")

    # 1. Force the global CMake build configuration profile to Debug
    set(CMAKE_BUILD_TYPE "Debug" CACHE STRING "Forced Debug mode for ASan/UBSan safety" FORCE)

    # 2. Clean out project-level internal logging or display variables if they exist
    if(CMAKE_CFLAGS)
        string(REPLACE "-O3" "-O0" CMAKE_CFLAGS "${CMAKE_CFLAGS}")
        string(REPLACE "-O2" "-O0" CMAKE_CFLAGS "${CMAKE_CFLAGS}")
        string(REPLACE "-march=native" "" CMAKE_CFLAGS "${CMAKE_CFLAGS}")
        set(CMAKE_CFLAGS "${CMAKE_CFLAGS} -fsanitize=address,undefined -fno-omit-frame-pointer -g" CACHE STRING "" FORCE)
    endif()

    # 3. Override standard global flag variables to ensure -O0 takes precedence
    set(CMAKE_C_FLAGS "-O0 -fsanitize=address,undefined -fno-omit-frame-pointer -g" CACHE STRING "" FORCE)
    set(CMAKE_CXX_FLAGS "-O0 -fsanitize=address,undefined -fno-omit-frame-pointer -g" CACHE STRING "" FORCE)

    # 4. Force the global linker toolchain to link the runtime sanitizer engines
    set(CMAKE_EXE_LINKER_FLAGS "-fsanitize=address,undefined" CACHE STRING "" FORCE)
    set(CMAKE_SHARED_LINKER_FLAGS "-fsanitize=address,undefined" CACHE STRING "" FORCE)

    # 5. Intercept and override compilation variables directly on all sub-targets
    foreach(target playfair fairplay_v2 dnssd llhttp airplay renderers uxplay)
        if(TARGET ${target})
            target_compile_options(${target} PRIVATE -O0 -fsanitize=address,undefined -fno-omit-frame-pointer -g)
            target_link_options(${target} PRIVATE -fsanitize=address,undefined)
        endif()
    endforeach()

    # Define the optimal diagnostic string for runtime execution
    # Added print_stacktrace=1 for UBSan to print clear code traces on undefined behavior
    set(ASAN_MAX_OPTIONS "detect_leaks=1:malloc_context_size=50:strict_string_checks=1:detect_stack_use_after_return=1:check_initialization_order=1")
    set(UBSAN_MAX_OPTIONS "print_stacktrace=1")

    # 6. Automatically inject settings for ctest (if unit tests are used)
    set_property(DIRECTORY PROPERTY TEST_ENVIRONMENT 
        "ASAN_OPTIONS=${ASAN_MAX_OPTIONS}"
        "UBSAN_OPTIONS=${UBSAN_MAX_OPTIONS}"
    )

    message(STATUS "---------------------------------------------------------------------")
    message(STATUS " ASAN + UBSAN RUNTIME INSTRUCTIONS:")
    message(STATUS " To run your compiled uxplay binary manually with maximum diagnostics,")
    message(STATUS " copy and paste some or all of the following command into your terminal execution shell:")
    message(STATUS " ")
    message(STATUS "   export ASAN_OPTIONS=${ASAN_MAX_OPTIONS}")
    message(STATUS "   export UBSAN_OPTIONS=${UBSAN_MAX_OPTIONS}")
    message(STATUS "   ./uxplay [your normal options]")
    message(STATUS " ")
    message(STATUS " (Alternatively, combine them into a single-line command:) ")
    message(STATUS "   ASAN_OPTIONS=${ASAN_MAX_OPTIONS} UBSAN_OPTIONS=${UBSAN_MAX_OPTIONS} ./uxplay")
    message(STATUS "---------------------------------------------------------------------")
else()
    message(STATUS "---------------------------------------------------------------------")
    message(STATUS " for debug builds with address and undefined variable checks (ASAN/UBSAN) use:")
    message(STATUS "         cmake -DENABLE_ASAN=1 ")
    message(STATUS "---------------------------------------------------------------------")
endif()


install( TARGETS  uxplay RUNTIME DESTINATION bin )
install( FILES uxplay.1 DESTINATION ${CMAKE_INSTALL_MANDIR}/man1 )
install( FILES README.md README.txt README.html LICENSE DESTINATION ${CMAKE_INSTALL_DOCDIR} ) 
install( FILES lib/llhttp/LICENSE-MIT DESTINATION ${CMAKE_INSTALL_DOCDIR}/llhttp )
install( FILES uxplay.service DESTINATION ${CMAKE_INSTALL_DOCDIR}/systemd ) 
install( FILES Bluetooth_LE_beacon/uxplay-beacon.1 DESTINATION ${CMAKE_INSTALL_MANDIR}/man1 )
install( FILES Bluetooth_LE_beacon/uxplay-beacon.py
         DESTINATION bin
         PERMISSIONS OWNER_EXECUTE OWNER_WRITE OWNER_READ GROUP_EXECUTE GROUP_READ  WORLD_EXECUTE WORLD_READ)
install( FILES Bluetooth_LE_beacon/uxplay_beacon_module_BleuIO.py
         DESTINATION bin
         PERMISSIONS  OWNER_WRITE OWNER_READ GROUP_READ WORLD_READ)

if (DBUS_FOUND)
install( FILES Bluetooth_LE_beacon/uxplay_beacon_module_BlueZ.py
         DESTINATION bin
         PERMISSIONS OWNER_WRITE OWNER_READ GROUP_READ WORLD_READ)
endif()

if (WIN32)
install( FILES Bluetooth_LE_beacon/uxplay_beacon_module_winrt.py
         DESTINATION bin
         PERMISSIONS OWNER_WRITE OWNER_READ GROUP_READ WORLD_READ)
endif()

if (UNIX AND NOT APPLE)
install( FILES Bluetooth_LE_beacon/uxplay_beacon_module_HCI.py
         DESTINATION bin
         PERMISSIONS OWNER_WRITE OWNER_READ GROUP_READ WORLD_READ)
endif()


# uninstall target
if(NOT TARGET uninstall)
  configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake_uninstall.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/cmake_uninstall.cmake"
    IMMEDIATE @ONLY)

  add_custom_target(uninstall
    COMMAND ${CMAKE_COMMAND} -P ${CMAKE_CURRENT_BINARY_DIR}/cmake_uninstall.cmake)
endif()


