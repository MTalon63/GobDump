#!/bin/bash
set -Eeo pipefail

if [[ -z "$GITHUB_WORKSPACE" ]]
then
    GITHUB_WORKSPACE=".."
    cd $( cd -- "$( dirname -- "${BASH_SOURCE[0]}" )" &> /dev/null && pwd )/../build

    echo "Workspace $GITHUB_WORKSPACE"
fi

# This is where the libraries are pulled & built in
working_dir="$GITHUB_WORKSPACE/deps-temp"
output_dir="$GITHUB_WORKSPACE/deps"

# Idempotency guard: if the deps output dir already exists (e.g. restored from
# the CI cache), skip the whole build so the script is safe to run unconditionally.
if [ -d "$output_dir" ]; then
    echo "Dependencies already built at $output_dir, skipping."
    exit 0
fi

# Libusb from homebrew is used
HOMEBREW_LIB="/usr/local"
if [[ $(uname -m) == 'arm64' ]]; then
  echo "Configured Homebrew for Silicon"
  HOMEBREW_LIB="/opt/homebrew"
fi

# Cleans up working space
rm -rf $working_dir
rm -rf $output_dir


# Canonicalization, directory creation
mkdir $output_dir
mkdir $output_dir/lib
mkdir $output_dir/include
cd $output_dir
output_dir=$(pwd)

echo "Dependencies will be saved at $output_dir"

mkdir $working_dir
cd $working_dir
working_dir=$(pwd)
echo "Dependencies will be built in: $working_dir"


echo "Setting up venv"
python3 -m venv venv
source venv/bin/activate
pip3 install mako

build_args="-DCMAKE_INSTALL_PREFIX=$output_dir -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_DEPLOYMENT_TARGET=$osx_target -DCMAKE_MACOSX_RPATH=ON -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DCMAKE_FIND_FRAMEWORK=LAST"
standard_include="$output_dir/include"
standard_lib="$output_dir/lib"
libusb_include="$HOMEBREW_LIB/opt/libusb/include/libusb-1.0"
libusb_lib="$HOMEBREW_LIB/opt/libusb/lib/libusb-1.0.0.dylib"

echo "Building Airspy..."
git clone https://github.com/airspy/airspyone_host --depth 1 #-b v1.0.10
cd airspyone_host/libairspy
mkdir build && cd build
cmake $build_args -DLIBUSB_INCLUDE_DIR=$libusb_include -DLIBUSB_LIBRARIES=$libusb_lib ..
make -j$(sysctl -n hw.logicalcpu)
make install
cd ../../..
rm -rf airspyone_host

echo "Building Airspy HF..."
git clone https://github.com/airspy/airspyhf --depth 1 #-b 1.6.8
cd airspyhf/libairspyhf
mkdir build && cd build
cmake $build_args -DLIBUSB_INCLUDE_DIR=$libusb_include -DLIBUSB_LIBRARIES=$libusb_lib ..
make -j$(sysctl -n hw.logicalcpu)
make install
cd ../../..
rm -rf airspyhf

echo "Building RTL-SDR..."
# Version comes from deps-versions.env, so Android, Linux, macOS and Windows ship the same
# pin. 2.0.3 is the first release that knows the RTL-SDR Blog V4L (the R828S tuner reports
# itself as an R820T-family part and is identified by its EEPROM strings).
RTL_SDR_TAG="$(sed -n 's/^RTL_SDR_TAG=//p' "$output_dir/../deps-versions.env" | tr -d '\r')"
if [ -z "$RTL_SDR_TAG" ]; then
    echo "error: RTL_SDR_TAG is missing from deps-versions.env" >&2
    exit 1
fi
git clone https://github.com/osmocom/rtl-sdr --depth 1 -b "$RTL_SDR_TAG"
cd rtl-sdr
mkdir build && cd build
cmake $build_args -DLIBUSB_INCLUDE_DIRS=$libusb_include -DLIBUSB_LIBRARIES=$libusb_lib ..
make -j$(sysctl -n hw.logicalcpu)
make install
cd ../..
rm -rf rtl-sdr

echo "Building HackRF..."
git clone https://github.com/greatscottgadgets/hackrf --depth 1
cd hackrf/host/libhackrf
mkdir build && cd build
cmake $build_args -DLIBUSB_INCLUDE_DIR=$libusb_include -DLIBUSB_LIBRARIES=$libusb_lib ..
make -j$(sysctl -n hw.logicalcpu)
make install
cd ../../../..
rm -rf hackrf

echo "Building HydraSDR..."
git clone https://github.com/hydrasdr/rfone_host -b v1.0.1
cd rfone_host/libhydrasdr
mkdir build && cd build
cmake $build_args -DLIBUSB_INCLUDE_DIR=$libusb_include -DLIBUSB_LIBRARIES=$libusb_lib ..
make -j$(sysctl -n hw.logicalcpu)
make install
cd ../../..
rm -rf rfone_host

echo "Building FobosSDR..."
git clone https://github.com/rigexpert/libfobos -b v.2.2.2
cd libfobos
sed -i '' 's/#target_link_libraries/target_link_libraries/' CMakeLists.txt
sed -i '' 's/"udev"/"udev" EXCLUDE_FROM_ALL/' CMakeLists.txt
mkdir build && cd build
# Fobos is incredibly picky about USB dirs for some reason, when it doesn't complain,
# everything else does - hardcoded them to make it shut up
cmake $build_args -DLIBUSB_LIBRARIES=$HOMEBREW_LIB/opt/libusb/lib/libusb-1.0.dylib -DLIBUSB_INCLUDE_DIRS=$HOMEBREW_LIB/opt/libusb/include \
 -DCMAKE_INSTALL_LIBDIR=$standard_lib ..
make -j$(sysctl -n hw.logicalcpu)
make install
cd ../..
rm -rf libfobos

echo "Building LimeSuite..."
git clone https://github.com/myriadrf/LimeSuite --depth 1
cd LimeSuite
mkdir build-dir && cd build-dir
cmake $build_args -DENABLE_GUI=OFF ..
make -j$(sysctl -n hw.logicalcpu)
make install
cd ../..
rm -rf LimeSuite

echo "Building libiio..."
git clone https://github.com/analogdevicesinc/libiio
cd libiio
git checkout a0eca0d
mkdir build && cd build
# Link the SDK's libxml2 (/usr/lib/libxml2.2.dylib, always present) instead of
# whatever conda/MacPorts libxml2 is on PATH, which drags in versioned ICU libs
# that are not shipped with us and break when that env updates.
sdk_path=$(xcrun --show-sdk-path)
cmake $build_args -DCMAKE_IGNORE_PREFIX_PATH="$CONDA_PREFIX;/opt/local" -DLIBXML2_LIBRARY=$sdk_path/usr/lib/libxml2.tbd -DLIBXML2_INCLUDE_DIR=$sdk_path/usr/include/libxml2 -DWITH_IIOD=OFF -DOSX_FRAMEWORK=OFF -DWITH_TESTS=OFF -DWITH_ZSTD=ON ..
make -j$(sysctl -n hw.logicalcpu)
make install
cd ../..
rm -rf libiio

echo "Building libad9361-iio..."
git clone https://github.com/analogdevicesinc/libad9361-iio
cd libad9361-iio
git checkout 2264074
sed -i '' 's/<iio\/iio.h>/<iio.h>/g' test/*.c    #Patch tests for macOS
sed -i '' 's/option(OSX_FRAMEWORK "Create a OSX_FRAMEWORK" ON)/option(OSX_FRAMEWORK "Create a OSX_FRAMEWORK" OFF)/' CMakeLists.txt    #Just a dylib, please!
sed -i '' 's|/Library/Frameworks|'"$PWD/deps"'|g' CMakeLists.txt  #No, don't build into /Library
mkdir build && cd build
cmake $build_args -DOSX_PACKAGE=OFF -DWITH_DOC=OFF -DENABLE_PACKAGING=OFF ..
make -j$(sysctl -n hw.logicalcpu)
make install
cd ../..
rm -rf libad9361-iio

echo "Building bladeRF..."
git clone https://github.com/Nuand/bladeRF
cd bladeRF
git checkout 2fbae2c
cd host && mkdir build && cd build
cmake $build_args -DTEST_LIBBLADERF=OFF ..
make -j$(sysctl -n hw.logicalcpu)
make install
cd ../../..
rm -rf bladeRF

echo "Building UHD (uhd-oc, the B210 overclocking fork)..."
git clone https://github.com/MothMaux/uhd-oc --depth 1 uhd
# Pinned: the fork is one author's branch and the hotplug patch below is line-sensitive.
UHD_OC_COMMIT=83d6440eaefbc5546057e0af57b30cc9be778ae6
if [ "$(git -C uhd rev-parse HEAD)" != "$UHD_OC_COMMIT" ]; then
    git -C uhd fetch --depth 1 origin "$UHD_OC_COMMIT" && git -C uhd checkout -q "$UHD_OC_COMMIT" \
        || echo "WARNING: could not check out uhd-oc $UHD_OC_COMMIT, building the branch head instead"
fi
PATCH_DIR="$( cd -- "$( dirname -- "${BASH_SOURCE[0]}" )/../patches" &> /dev/null && pwd )"
git -C uhd apply --ignore-whitespace -p1 "$PATCH_DIR/uhd-4.10-b200-hotplug.patch"
git -C uhd apply --ignore-whitespace -p1 "$PATCH_DIR/uhd-b200-fast-firmware-load.patch"
git -C uhd apply --ignore-whitespace -p1 "$PATCH_DIR/uhd-ad9361-filter-fixes.patch"
cd uhd/host
sed -i '' 's/ appropriately or"/");/g' lib/utils/paths.cpp                          #Disable non-applicable help
sed -i '' '/follow the below instructions to download/{N;d;}' lib/utils/paths.cpp
# boost_system isn't shipped standalone anymore, this makes sure it doesn't try finding it
sed -i '' '/^set(UHD_BOOST_REQUIRED_COMPONENTS/,/^[[:space:]]*)/{/^[[:space:]]*system[[:space:]]*$/d;}' CMakeLists.txt
mkdir build && cd build
cmake $build_args -Dboost_system_DIR=$HOMEBREW_LIB/opt/boost/lib/cmake/Boost-1.90.0 -DENABLE_MAN_PAGES=OFF -DENABLE_MANUAL=OFF -DENABLE_PYTHON_API=OFF -DENABLE_EXAMPLES=OFF -DENABLE_UTILS=OFF -DENABLE_TESTS=OFF ..
make -j$(sysctl -n hw.logicalcpu)
make install
cd ../../..
rm -rf uhd


echo "Building BirriaSDR..."
git clone https://github.com/MTalon63/BirriaSDR.git --depth 1 -b gobdump-dep
cd BirriaSDR
mkdir build && cd build
cmake $build_args -DBUILD_TESTING=OFF -DBIRRIASDR_SOAPY=OFF -DLIBUSB_INCLUDE_DIR=$libusb_include -DLIBUSB_LIBRARY=$libusb_lib ..
make -j$(sysctl -n hw.logicalcpu)
make install
cd ../..
rm -rf BirriaSDR

# Broken after satdump page update xd
# echo "Adding SDRPlay Library..."
# curl -LJ --output sdrplay-macos.zip https://www.satdump.org/sdrplay-macos.zip
# unzip sdrplay-macos.zip
# cp sdrplay-macos/lib/* $output_dir/lib
# cp sdrplay-macos/include/* $output_dir/include
# cd $output_dir/lib
# ln -s libsdrplay_api.3.15.dylib libsdrplay_api.dylib
# cd -
# rm -rf sdrplay-macos*

deactivate #Exit the venv

echo "Cleaning up..."
rm -r $working_dir

# Sanity check
if [ ! -d $output_dir ] ; then
    echo "Something went wrong, deps directory does not exist!"
    exit 1
fi

echo "Done!"
