#!/bin/sh
set -e

OUTPUT_DIR=$PWD/output
DEPS_DIR=$PWD

# Utils
get_cmake_command() {
    echo "-DCMAKE_TOOLCHAIN_FILE=$ANDROID_HOME/ndk/25.2.9519653/build/cmake/android.toolchain.cmake -DANDROID_ABI=$1 -DANDROID_PLATFORM=android-24"
}

# Packages
build_cpufeatures() {
    echo "--- cpu_features $1"
    cd cpu_features
    mkdir build
    cd build
    cmake $(get_cmake_command $1) -DBUILD_TESTING=OFF -DBUILD_EXECUTABLE=OFF -DCMAKE_INSTALL_PREFIX=$OUTPUT_DIR/$1 ..
    make -j$(nproc) install
    cd ..
    rm -rf build
    cd ..
}

build_volk() {
    echo "--- Volk $1"
    cd volk
    mkdir build
    cd build
    cmake $(get_cmake_command $1) -DCMAKE_FIND_ROOT_PATH=$OUTPUT_DIR/$1 -DENABLE_TESTING=OFF -DENABLE_MODTOOL=OFF -DENABLE_STATIC_LIBS=ON -DCMAKE_INSTALL_PREFIX=$OUTPUT_DIR/$1 ..
    make -j$(nproc) install
    cd ..
    rm -rf build
    cd ..
}

build_zlib() {
    echo "--- ZLib $1"
    cd zlib
    mkdir build
    cd build
    cmake $(get_cmake_command $1) -DCMAKE_INSTALL_PREFIX=$OUTPUT_DIR/$1 ..
    make -j$(nproc) install
    cd ..
    rm -rf build
    cd ..
}

build_libpng() {
    echo "--- LibPNG $1"
    cd libpng
    mkdir build
    cd build
    cmake $(get_cmake_command $1) -DPNG_EXECUTABLES=OFF -DPNG_TESTS=OFF -DPNG_SHARED=OFF -DCMAKE_INSTALL_PREFIX=$OUTPUT_DIR/$1 ..
    make -j$(nproc) install
    cd ..
    rm -rf build
    cd ..
}

build_fftw3() {
    echo "--- FFTW3 $1"
    cd fftw3
    mkdir build
    cd build
    # FFTW 3.3.10 asks for cmake_minimum_required(VERSION 3.0), which CMake 4.x refuses
    cmake $(get_cmake_command $1) -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DCMAKE_INSTALL_PREFIX=$OUTPUT_DIR/$1 -DBUILD_SHARED_LIBS=OFF -DENABLE_FLOAT=ON ..
    make -j$(nproc) install
    cd ..
    rm -rf build
    cd ..
}

build_wolfssl() {
    echo "--- wolfssl $1"
    cd wolfssl
    mkdir build
    cd build
    cmake $(get_cmake_command $1) -DBUILD_SHARED_LIBS=no -DWOLFSSL_CURL=yes -DWOLFSSL_CRYPT_TESTS=no -DWOLFSSL_EXAMPLES=no -DCMAKE_INSTALL_PREFIX=$OUTPUT_DIR/$1 ..
    make -j$(nproc) install
    cd ..
    rm -rf build
    cd ..
}

build_curl() {
    echo "--- curl $1"
    cd curl
    mkdir build
    cd build
    cmake $(get_cmake_command $1) -DCMAKE_INSTALL_PREFIX=$OUTPUT_DIR/$1 -DHTTP_ONLY=ON -DBUILD_STATIC_LIBS=ON -DCURL_USE_WOLFSSL=ON -DUSE_LIBIDN2=OFF -DWolfSSL_INCLUDE_DIR=$OUTPUT_DIR/$1/include -DWolfSSL_LIBRARY=$OUTPUT_DIR/$1/lib/libwolfssl.a ..
    make -j$(nproc) install
    cd ..
    rm -rf build
    cd ..
}

build_nng() {
    echo "--- nng $1"
    cd nng
    mkdir build
    cd build
    cmake $(get_cmake_command $1) -DCMAKE_INSTALL_PREFIX=$OUTPUT_DIR/$1 -DNNG_TOOLS=OFF -DNNG_TESTS=OFF -DNNG_ENABLE_NNGCAT=OFF ..
    make -j$(nproc) install
    cd ..
    rm -rf build
    cd ..
}

build_sqlite() {
    echo "--- sqlite $1"
    cd sqlite-src
    mkdir build
    cd build
    cmake $(get_cmake_command $1) -DCMAKE_INSTALL_PREFIX=$OUTPUT_DIR/$1 ..
    make -j$(nproc) install
    cd ..
    rm -rf build
    cd ..
}

build_zstd() {
    echo "--- zstd $1"
    cd zstd
    mkdir build2
    cd build2
    # zstd defaults multithreading OFF on Android, which silently makes ZSTD_c_nbWorkers a
    # no-op; live ZIQ recordings need its worker pool.
    cmake $(get_cmake_command $1) -DZSTD_BUILD_PROGRAMS=OFF -DCMAKE_INSTALL_PREFIX=$OUTPUT_DIR/$1 ../build/cmake -DZSTD_BUILD_STATIC=ON -DZSTD_BUILD_SHARED=OFF -DZSTD_MULTITHREAD_SUPPORT=ON
    make -j$(nproc) install
    cd ..
    rm -rf build2
    cd ..
}

build_tiff() {
    echo "--- libtiff $1"
    cd libtiff
    mkdir build2
    cd build2
    cmake $(get_cmake_command $1) -DBUILD_SHARED_LIBS=OFF -Dtiff-tools=OFF -Dtiff-tests=OFF -Dtiff-docs=OFF -DCMAKE_INSTALL_PREFIX=$OUTPUT_DIR/$1 ..
    make -j$(nproc) install
    cd ..
    rm -rf build2
    cd ..
}

build_hdf5() {
    echo "--- hdf5 $1"
    cd hdf5
    mkdir build2
    cd build2
    cmake $(get_cmake_command $1) -DBUILD_SHARED_LIBS=OFF -DHDF5_BUILD_CPP_LIB=1 -DCMAKE_INSTALL_PREFIX=$OUTPUT_DIR/$1 ..
    make -j$(nproc) install
    cd ..
    rm -rf build2
    cd ..
}

# Build packages
git clone https://github.com/wolfSSL/wolfssl --depth 1 -b v5.7.2-stable
build_wolfssl armeabi-v7a
build_wolfssl arm64-v8a
build_wolfssl x86
build_wolfssl x86_64
rm -rf wolfssl

git clone https://github.com/curl/curl --depth 1 -b curl-8_9_1
build_curl armeabi-v7a
build_curl arm64-v8a
build_curl x86
build_curl x86_64
rm -rf curl

git clone https://github.com/google/cpu_features --depth 1 -b v0.9.0
build_cpufeatures armeabi-v7a
build_cpufeatures arm64-v8a
build_cpufeatures x86
build_cpufeatures x86_64
rm -rf cpu_features

# Requires python3-mako
git clone https://github.com/gnuradio/volk --depth 1 -b v3.1.2
build_volk armeabi-v7a
build_volk arm64-v8a
build_volk x86
build_volk x86_64
rm -rf volk

git clone https://github.com/madler/zlib --depth 1 -b v1.3.1
build_zlib armeabi-v7a
build_zlib arm64-v8a
build_zlib x86
build_zlib x86_64
rm -rf zlib

git clone https://github.com/glennrp/libpng --depth 1 -b v1.6.43
build_libpng armeabi-v7a
build_libpng arm64-v8a
build_libpng x86
build_libpng x86_64
rm -rf libpng

wget -q http://www.fftw.org/fftw-3.3.10.tar.gz && tar -zxf fftw-3.3.10.tar.gz && mv fftw-3.3.10 fftw3 && rm fftw-3.3.10.tar.gz
build_fftw3 armeabi-v7a
build_fftw3 arm64-v8a
build_fftw3 x86
build_fftw3 x86_64
rm -rf fftw3

git clone https://github.com/nanomsg/nng --depth 1 -b v1.8.0
build_nng armeabi-v7a
build_nng arm64-v8a
build_nng x86
build_nng x86_64
rm -rf nng

# Use the official SQLite amalgamation with an inline CMakeLists.txt
wget -q https://www.sqlite.org/2024/sqlite-amalgamation-3460100.zip
unzip -q sqlite-amalgamation-3460100.zip
mv sqlite-amalgamation-3460100 sqlite-src
cat > sqlite-src/CMakeLists.txt << 'SQLITE_CMAKE_EOF'
cmake_minimum_required(VERSION 3.10)
project(sqlite3 C)
add_library(sqlite3 STATIC sqlite3.c)
target_include_directories(sqlite3 PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
    $<INSTALL_INTERFACE:include>)
install(TARGETS sqlite3 ARCHIVE DESTINATION lib)
install(FILES sqlite3.h sqlite3ext.h DESTINATION include)
SQLITE_CMAKE_EOF
build_sqlite armeabi-v7a
build_sqlite arm64-v8a
build_sqlite x86
build_sqlite x86_64
rm -rf sqlite-src sqlite-amalgamation-3460100.zip

git clone https://github.com/facebook/zstd --depth 1 -b v1.5.6
build_zstd armeabi-v7a
build_zstd arm64-v8a
build_zstd x86
build_zstd x86_64
rm -rf zstd

git clone https://github.com/libsdl-org/libtiff --depth 1 -b v4.6.0
build_tiff armeabi-v7a
build_tiff arm64-v8a
build_tiff x86
build_tiff x86_64
rm -rf libtiff

git clone https://github.com/HDFGroup/hdf5 --depth 1 -b hdf5_2_0_0
build_hdf5 armeabi-v7a
build_hdf5 arm64-v8a
build_hdf5 x86
build_hdf5 x86_64
rm -rf hdf5

# LibUSB (static, for UHD; the app builds its own copy but UHD needs one to link against)
# $2 is the source tree, $3 the directory holding config.h (upstream keeps the Android one
# in android/). The vendored tree at android/deps/libusb is left alone: it is the app's
# copy and carries a JNI shim that must not end up in UHD's static library.
build_libusb() {
    ABI=$1
    SRC=${2:-libusb}
    CFG=${3:-$SRC}
    LIBSRC=$SRC/libusb
    echo "--- LibUSB $ABI from $LIBSRC"
    case "$ABI" in
        arm64-v8a) TRIPLE=aarch64-linux-android ;;
        armeabi-v7a) TRIPLE=armv7a-linux-androideabi ;;
        x86) TRIPLE=i686-linux-android ;;
        x86_64) TRIPLE=x86_64-linux-android ;;
    esac
    NDK_BIN=$ANDROID_HOME/ndk/25.2.9519653/toolchains/llvm/prebuilt/linux-x86_64
    OBJ_DIR=libusb-obj-$ABI
    rm -rf $OBJ_DIR && mkdir -p $OBJ_DIR
    # Explicit list: upstream's tree also holds the backends of every other OS.
    for f in $LIBSRC/core.c $LIBSRC/descriptor.c $LIBSRC/hotplug.c $LIBSRC/io.c \
             $LIBSRC/strerror.c $LIBSRC/sync.c \
             $LIBSRC/os/events_posix.c $LIBSRC/os/threads_posix.c \
             $LIBSRC/os/linux_netlink.c $LIBSRC/os/linux_usbfs.c; do
        $NDK_BIN/bin/${TRIPLE}24-clang --sysroot=$NDK_BIN/sysroot -fPIC -O2 \
            -I$LIBSRC -I$CFG -I$ANDROID_HOME/ndk/25.2.9519653/sources/android/native_app_glue \
            -c $f -o $OBJ_DIR/$(basename $f).o
    done
    $NDK_BIN/bin/llvm-ar rcs $OUTPUT_DIR/$ABI/lib/libusb.a $OBJ_DIR/*.o
    rm -rf $OBJ_DIR
}

# Boost, for UHD (arm64-v8a only)
build_boost() {
    echo "--- Boost $1"
    cd boost
    ./bootstrap.sh --with-libraries=thread,system,chrono,date_time,filesystem,program_options,serialization > /dev/null
    NDK_BIN=$ANDROID_HOME/ndk/25.2.9519653/toolchains/llvm/prebuilt/linux-x86_64
    cat > user-config.jam <<EOF
using clang : : $NDK_BIN/bin/aarch64-linux-android24-clang++
  : <compileflags>--sysroot=$NDK_BIN/sysroot <compileflags>-fPIC <compileflags>-std=c++17 <compileflags>-DANDROID ;
EOF
    ./b2 -j$(nproc) --user-config=user-config.jam toolset=clang target-os=android \
        binary-format=elf abi=aapcs architecture=arm address-model=64 \
        threading=multi link=static runtime-link=static variant=release \
        --with-thread --with-chrono --with-date_time --with-filesystem \
        --with-program_options --with-serialization --with-system \
        --prefix=$OUTPUT_DIR/$1 install > /dev/null
    cd ..
}

# UHD, for USRP/B2xx support (arm64-v8a only). Patched for Android, see
# patches/uhd-android.patch. Boost must be built first.
build_uhd() {
    echo "--- UHD $1 ($2)"
    # Everything happens in a subshell so the caller's working directory survives, whatever path
    # the source tree lives at (UHD_OC_SRC can be anywhere on disk).
    (
        cd "$2"
        mkdir -p build
        cd build
        # bionic has no wordexp/gethostid and libc++ needs explicit includes; the patch
        # in patches/ takes care of that, plus Boost::system which Boost's CMake config
        # no longer implies.
        PYTHONPATH=$PYTHONPATH:/usr/lib/python3/dist-packages cmake $(get_cmake_command $1) \
            -G Ninja \
            -DCMAKE_BUILD_TYPE=Release \
            -DCMAKE_FIND_ROOT_PATH_MODE_PACKAGE=BOTH \
            -DCMAKE_FIND_ROOT_PATH_MODE_LIBRARY=BOTH \
            -DCMAKE_FIND_ROOT_PATH_MODE_INCLUDE=BOTH \
            -DCMAKE_DISABLE_FIND_PACKAGE_pybind11=ON \
            -DCMAKE_PREFIX_PATH=$OUTPUT_DIR/$1 \
            -DBoost_DIR=$OUTPUT_DIR/$1/lib/cmake/Boost-1.86.0 \
            -DBoost_USE_STATIC_LIBS=ON -DBoost_USE_STATIC_RUNTIME=ON \
            -DLIBUSB_INCLUDE_DIR=$UHD_LIBUSB_INCLUDE_DIR \
            -DLIBUSB_LIBRARIES=$OUTPUT_DIR/$1/lib/libusb.a \
            -DENABLE_USB=ON -DENABLE_B200=ON -DENABLE_STATIC_LIBS=ON \
            -DENABLE_TESTS=OFF -DENABLE_EXAMPLES=OFF -DENABLE_PYTHON_API=OFF \
            -DENABLE_UTILS=OFF -DENABLE_DOXYGEN=OFF -DENABLE_MANUAL=OFF ../host
        ninja -j$(nproc) uhd_static
        # 'ninja install' tries to link the utilities, which fails on Android (-lpthread);
        # the app only needs the headers and the static library.
        cp -r ../host/include/* $OUTPUT_DIR/$1/include/
        # version.hpp and config.hpp are generated during the build. UHD's own config.h
        # must NOT be installed here: the shared include directory is on the compiler's
        # include path for every dep, and libusb's '#include <config.h>' would pick it up
        # instead of its own.
        cp -r include/uhd/* $OUTPUT_DIR/$1/include/uhd/
        cp lib/libuhd.a $OUTPUT_DIR/$1/lib/
    )
    rm -rf "$2/build"
}

# USRP support (arm64-v8a only): libusb and Boost are prerequisites for UHD.
# Clone upstream into its own directory - android/deps/libusb already holds the app's
# vendored copy, so cloning over it fails - and use upstream's android/config.h.
# UHD compiles against the upstream header; android/deps/libusb is the app's own 1.0.24
# copy, and its libiio usb.c still uses ZERO_SIZED_ARRAY (gone in 1.0.27). So keep the two
# out of each other's way: no header goes into the shared output include directory, and UHD
# is pointed at the source tree instead. libusb-src survives until UHD is built.
rm -rf libusb-src
git clone https://github.com/libusb/libusb --depth 1 -b v1.0.27 libusb-src
build_libusb arm64-v8a libusb-src libusb-src/android
UHD_LIBUSB_INCLUDE_DIR=$PWD/libusb-src/libusb

wget -q https://archives.boost.io/release/1.86.0/source/boost_1_86_0.tar.bz2
tar -xjf boost_1_86_0.tar.bz2 && mv boost_1_86_0 boost
build_boost arm64-v8a
rm -rf boost boost_1_86_0.tar.bz2

# uhd-oc: the B210 overclocking fork (sample rates up to 122.88 MSPS, FIR and RX
# timing fixes above 100 MSPS). Based on UHD 4.9, so it takes its own patch set.
#
# Set UHD_OC_SRC to build against an existing checkout instead of cloning, e.g. a local port
# carrying the same changes on a newer UHD base. The checkout is expected to have the bionic and
# hotplug changes already applied; nothing is patched in that case.
# Patches live in <repo>/patches; resolve them from the script, not from whichever
# directory we happen to be in (uhd-oc/ sits two levels below it, not above).
PATCH_DIR=$(cd "$(dirname "$0")/../../patches" && pwd)

if [ -n "$UHD_OC_SRC" ]; then
    echo "Using uhd-oc from $UHD_OC_SRC"
    UHD_OC_DIR="$UHD_OC_SRC"
    REMOVE_UHD_OC=0
else
    # Pinned to the commit this was developed against: the fork is one author's branch and the
    # patches below are line-sensitive. Best effort - a server that refuses to serve the object
    # must not break the build, so it falls back to the branch head with a warning.
    UHD_OC_COMMIT=83d6440eaefbc5546057e0af57b30cc9be778ae6
    git clone https://github.com/MothMaux/uhd-oc --depth 1
    if [ "$(git -C uhd-oc rev-parse HEAD)" != "$UHD_OC_COMMIT" ]; then
        git -C uhd-oc fetch --depth 1 origin "$UHD_OC_COMMIT" \
            && git -C uhd-oc checkout -q "$UHD_OC_COMMIT" \
            || echo "WARNING: could not check out uhd-oc $UHD_OC_COMMIT, building the branch head instead"
    fi
    # Four patches: the bionic fixes (wordexp/gethostid/Boost::system), the B200 hotplug set,
    # coalesced FX3 firmware loading, and the AD9361 filter fixes.
    git -C uhd-oc apply --ignore-whitespace -p1 "$PATCH_DIR/uhd-android-4.9.patch"
    git -C uhd-oc apply --ignore-whitespace -p1 "$PATCH_DIR/uhd-4.10-b200-hotplug.patch"
    git -C uhd-oc apply --ignore-whitespace -p1 "$PATCH_DIR/uhd-b200-fast-firmware-load.patch"
    git -C uhd-oc apply --ignore-whitespace -p1 "$PATCH_DIR/uhd-ad9361-filter-fixes.patch"
    UHD_OC_DIR=uhd-oc
    REMOVE_UHD_OC=1
fi

build_uhd arm64-v8a "$UHD_OC_DIR"
rm -rf libusb-src

if [ "$REMOVE_UHD_OC" = "1" ]; then
    rm -rf uhd-oc
fi
