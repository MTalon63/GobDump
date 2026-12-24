cmake_minimum_required(VERSION 3.12)
project(usrp_sdr_support)


if(ANDROID AND TARGET uhd)
    # UHD is cross-built for arm64-v8a by android/deps/build.sh. libusb is not linked
    # here: the app's own 'usb' target is the patched copy that hands libusb the
    # JavaVM, which is what makes USB devices reachable from an Android app.
    message("Building with USRP support")
    file(GLOB_RECURSE usrp_sdr_support_CPPS *.cpp)
    add_library(usrp_sdr_support SHARED ${usrp_sdr_support_CPPS})
    target_include_directories(usrp_sdr_support PUBLIC src ${CMAKE_CURRENT_LIST_DIR}/../../../src-core/libs/miniz)

    # UHD registers its device backends in static initialisers, so the archive has to
    # be pulled in wholesale or a statically linked build finds no devices at all.
    target_link_libraries(usrp_sdr_support PUBLIC
        gobdump_core
        usb
        -Wl,--whole-archive ${CMAKE_SOURCE_DIR}/deps/output/${ANDROID_ABI}/lib/libuhd.a -Wl,--no-whole-archive
        boost_thread
        boost_chrono
        boost_date_time
        boost_filesystem
        boost_program_options
        boost_serialization
        boost_system
        boost_atomic
    )
    # libuhd carries debug info; without this the plugin is a 340 MB .so.
    target_link_options(usrp_sdr_support PRIVATE -Wl,-s)
    install(TARGETS usrp_sdr_support DESTINATION ${CMAKE_INSTALL_LIBDIR}/gobdump/plugins)
else()
    find_library(UHD_LIBRARY uhd)

    if(UHD_LIBRARY)
        message("Building with USRP support")
        file(GLOB_RECURSE usrp_sdr_support_CPPS *.cpp)
        add_library(usrp_sdr_support SHARED ${usrp_sdr_support_CPPS})
        target_include_directories(usrp_sdr_support PUBLIC src ${CMAKE_CURRENT_LIST_DIR}/../../../src-core/libs/miniz)

        # If the library comes from deps/, take the headers from there as well. Without this,
        # <uhd/...> resolves to whatever UHD is installed system-wide (/usr/local/include on this
        # dev box) and a header/library version mismatch shows up much later as a jump into
        # garbage inside libuhd when a device is opened.
        get_filename_component(_uhd_lib_real "${UHD_LIBRARY}" REALPATH)
        get_filename_component(_uhd_lib_dir "${_uhd_lib_real}" DIRECTORY)
        get_filename_component(_uhd_deps_real "${CMAKE_SOURCE_DIR}/deps" REALPATH)
        string(FIND "${_uhd_lib_real}" "${_uhd_deps_real}/" _uhd_lib_in_deps)
        if(_uhd_lib_in_deps EQUAL 0 AND EXISTS "${_uhd_deps_real}/include/uhd/version.hpp")
            set(_uhd_include_dir "${_uhd_deps_real}/include")
        else()
            # UHD may be installed outside the system prefixes (e.g. in a Conda
            # environment), while CMake can still find its library. Search the
            # matching prefix too so we don't compile against unrelated headers.
            find_path(_uhd_include_dir uhd.h
                HINTS "${_uhd_lib_dir}/../include" "${_uhd_lib_dir}/../../include")
        endif()
        if(_uhd_include_dir)
            message("Using USRP headers from ${_uhd_include_dir}")
            target_include_directories(usrp_sdr_support PUBLIC "${_uhd_include_dir}")
        else()
            message(FATAL_ERROR "UHD library found at ${UHD_LIBRARY}, but uhd.h was not found alongside it")
        endif()

        if(MSVC)
            target_link_libraries(usrp_sdr_support PUBLIC gobdump_core uhd.dll)
            install(TARGETS usrp_sdr_support DESTINATION ${CMAKE_INSTALL_LIBDIR}/gobdump/plugins RUNTIME_DEPENDENCY_SET gobdump_deps)
        else()
            target_link_libraries(usrp_sdr_support PUBLIC gobdump_core ${UHD_LIBRARY})
            install(TARGETS usrp_sdr_support DESTINATION ${CMAKE_INSTALL_LIBDIR}/gobdump/plugins)

            if(UNIX AND NOT APPLE AND NOT ANDROID)
                get_filename_component(UHD_LIBRARY_REAL "${UHD_LIBRARY}" REALPATH)
                string(FIND "${UHD_LIBRARY_REAL}" "${CMAKE_SOURCE_DIR}/deps/" UHD_DEPS_PREFIX)
                if(UHD_DEPS_PREFIX EQUAL 0)
                    install(FILES "${UHD_LIBRARY_REAL}" DESTINATION ${CMAKE_INSTALL_LIBDIR}/gobdump)
                endif()
            endif()
        endif()
    else()
        message("UHD Library could not be found! Not building.")
    endif()
endif()
