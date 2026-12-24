cmake_minimum_required(VERSION 3.12)
project(plutosdr_sdr_support)


# Prefer the libiio/libad9361 built by build_deps.sh over a system-wide ADI
# framework install: macOS searches frameworks first by default, and those
# carry their own (often stale) rpaths.
set(CMAKE_FIND_FRAMEWORK LAST)
find_library(IIO_LIBRARY iio HINTS ${CMAKE_SOURCE_DIR}/deps/lib)
find_library(AD9361_LIBRARY ad9361 HINTS ${CMAKE_SOURCE_DIR}/deps/lib)

if((IIO_LIBRARY AND AD9361_LIBRARY) OR ANDROID)
    message("Building with PlutoSDR support")
    file(GLOB_RECURSE plutosdr_sdr_support_CPPS *.cpp)
    add_library(plutosdr_sdr_support SHARED ${plutosdr_sdr_support_CPPS})
    target_include_directories(plutosdr_sdr_support PUBLIC src)

    if(MSVC)
        target_link_libraries(plutosdr_sdr_support PUBLIC gobdump_core libiio.dll libad9361.dll)
        install(TARGETS plutosdr_sdr_support DESTINATION ${CMAKE_INSTALL_LIBDIR}/gobdump/plugins RUNTIME_DEPENDENCY_SET gobdump_deps)
    elseif(ANDROID)
        target_link_libraries(plutosdr_sdr_support PUBLIC gobdump_core iio ad9361iio)
        target_include_directories(plutosdr_sdr_support PUBLIC ../../../android/deps/libiio ../../../android/deps/libad9361-iio)
        install(TARGETS plutosdr_sdr_support DESTINATION ${CMAKE_INSTALL_LIBDIR}/gobdump/plugins)
    else()
        target_link_libraries(plutosdr_sdr_support PUBLIC gobdump_core ${IIO_LIBRARY} ${AD9361_LIBRARY})
        install(TARGETS plutosdr_sdr_support DESTINATION ${CMAKE_INSTALL_LIBDIR}/gobdump/plugins)
    endif()
else()
    message("IIO or AD9361 Library could not be found! Not building.")
endif()