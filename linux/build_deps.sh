#!/bin/bash
set -Eeo pipefail

SCRIPT_DIR="$( cd -- "$( dirname -- "${BASH_SOURCE[0]}" )" &> /dev/null && pwd )"
REPO_DIR="$( cd -- "$SCRIPT_DIR/.." && pwd )"

# uhd-oc: the B210 overclocking fork (sample rates up to 122.88 MSPS, FIR and RX timing fixes
# above 100 MSPS). It is a UHD 4.9 fork, so it takes the same hotplug patch as Android does.
# Every platform builds this one, which is what makes the "Allow overclocking" switch mean the
# same thing everywhere; upstream UHD caps the AD9361 well below this.
UHD_REPO="https://github.com/MothMaux/uhd-oc"
UHD_COMMIT="83d6440eaefbc5546057e0af57b30cc9be778ae6"
UHD_PATCHES=(
    "$REPO_DIR/patches/uhd-4.10-b200-hotplug.patch"
    "$REPO_DIR/patches/uhd-b200-fast-firmware-load.patch"
    "$REPO_DIR/patches/uhd-ad9361-filter-fixes.patch"
)
working_dir="$REPO_DIR/deps-temp"
output_dir="$REPO_DIR/deps"

# BirriaSDR is not packaged; built from MTalon63's fork, same pin as windows/Setup-MSYS2.sh.
if [ ! -f "$output_dir/.birria-built" ]; then
    echo "Building BirriaSDR..."
    mkdir -p "$working_dir" "$output_dir"
    rm -rf "$working_dir/birriasdr"
    git clone --depth 1 -b gobdump-dep https://github.com/MTalon63/BirriaSDR.git "$working_dir/birriasdr"
    cmake -S "$working_dir/birriasdr" -B "$working_dir/birriasdr/build" -G Ninja         -DCMAKE_BUILD_TYPE=Release         -DCMAKE_INSTALL_PREFIX="$output_dir"         -DBUILD_TESTING=OFF         -DBIRRIASDR_SOAPY=OFF
    cmake --build "$working_dir/birriasdr/build" --parallel "$(nproc)"
    cmake --install "$working_dir/birriasdr/build"
    rm -rf "$working_dir/birriasdr"
    touch "$output_dir/.birria-built"
    echo "BirriaSDR installed to $output_dir"
else
    echo "BirriaSDR already built at $output_dir, skipping."
fi

# rtl-sdr: Ubuntu still ships 2.0.1/2.0.2, which predates the RTL-SDR Blog V4L (see
# deps-versions.env), so the pinned release is built here and linked out of deps/ instead.
RTL_SDR_TAG="$(sed -n 's/^RTL_SDR_TAG=//p' "$REPO_DIR/deps-versions.env" | tr -d '\r')"
if [ -z "$RTL_SDR_TAG" ]; then
    echo "error: RTL_SDR_TAG is missing from deps-versions.env" >&2
    exit 1
fi

if [ -f "$output_dir/.rtlsdr-built" ] && [ "$(cat "$output_dir/.rtlsdr-built")" = "$RTL_SDR_TAG" ]; then
    echo "rtl-sdr $RTL_SDR_TAG already built at $output_dir, skipping."
else
    echo "Building rtl-sdr $RTL_SDR_TAG..."
    mkdir -p "$working_dir" "$output_dir"
    rm -rf "$working_dir/rtl-sdr"
    git clone --depth 1 -b "$RTL_SDR_TAG" https://github.com/osmocom/rtl-sdr "$working_dir/rtl-sdr"
    cmake -S "$working_dir/rtl-sdr" -B "$working_dir/rtl-sdr/build" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX="$output_dir" \
        -DDETACH_KERNEL_DRIVER=ON
    cmake --build "$working_dir/rtl-sdr/build" --parallel "$(nproc)"
    cmake --install "$working_dir/rtl-sdr/build"
    rm -rf "$working_dir/rtl-sdr"
    echo "$RTL_SDR_TAG" > "$output_dir/.rtlsdr-built"
    echo "rtl-sdr $RTL_SDR_TAG installed to $output_dir"
fi

if [ "${GOBDUMP_UHD_NO_PATCH:-0}" = "1" ]; then
    UHD_VARIANT=vanilla
else
    UHD_VARIANT=patched
fi

if [ -f "$output_dir/.uhd-built" ]; then
    BUILT_VARIANT="$(cat "$output_dir/.uhd-built" 2>/dev/null)"
    # Older runs left the marker empty; those were all patched builds.
    [ -z "$BUILT_VARIANT" ] && BUILT_VARIANT=patched
    if [ "$BUILT_VARIANT" = "$UHD_VARIANT" ]; then
        echo "A $UHD_VARIANT UHD is already built at $output_dir, skipping."
        exit 0
    fi
    echo "error: $output_dir holds a $BUILT_VARIANT UHD but $UHD_VARIANT was requested." >&2
    echo "       Delete $output_dir to rebuild (it also holds the other deps)." >&2
    exit 1
fi

for tool in git cmake ninja; do
    if ! command -v "$tool" > /dev/null 2>&1; then
        echo "error: '$tool' is required to build UHD" >&2
        exit 1
    fi
done

if ! command -v python3 > /dev/null 2>&1 || ! python3 -c "import mako" > /dev/null 2>&1; then
    echo "error: UHD needs python3 with the 'mako' module (apt install python3-mako)" >&2
    exit 1
fi

mkdir -p "$working_dir"
cd "$working_dir"

# A deps/uhd left over from an earlier build is Ettus' 4.10: different base, so it is replaced
# rather than patched.
if [ -d uhd/.git ] && ! git -C uhd remote get-url origin 2>/dev/null | grep -q "uhd-oc"; then
    rm -rf uhd
fi

if [ ! -d uhd/.git ]; then
    rm -rf uhd
    git clone "$UHD_REPO" --depth 1 uhd
    # Pinned, because the patch below is line-sensitive and the fork is one author's branch.
    # Best effort: a server that refuses the object must not break the build.
    if [ "$(git -C uhd rev-parse HEAD)" != "$UHD_COMMIT" ]; then
        git -C uhd fetch --depth 1 origin "$UHD_COMMIT" \
            && git -C uhd checkout -q "$UHD_COMMIT" \
            || echo "WARNING: could not check out uhd-oc $UHD_COMMIT, building the branch head instead"
    fi
fi

if [ "${GOBDUMP_UHD_NO_PATCH:-0}" = "1" ]; then
    echo "GOBDUMP_UHD_NO_PATCH=1: building vanilla UHD, unplug safety is at your own risk"
else
    for patch in "${UHD_PATCHES[@]}"; do
        if git -C uhd apply --check --ignore-whitespace -p1 "$patch" 2> /dev/null; then
            echo "Applying GobDump UHD patch $(basename "$patch")..."
            git -C uhd apply --ignore-whitespace -p1 "$patch"
        elif ! git -C uhd apply --reverse --check --ignore-whitespace -p1 "$patch" 2> /dev/null; then
            echo "error: cannot apply $patch" >&2
            exit 1
        fi
    done
fi

cmake -S uhd/host -B uhd/host/build -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$output_dir" \
    -DUHD_IMAGES_DIR=/usr/share/uhd/images \
    -DENABLE_MAN_PAGES=OFF \
    -DENABLE_MANUAL=OFF \
    -DENABLE_PYTHON_API=OFF \
    -DENABLE_EXAMPLES=OFF \
    -DENABLE_UTILS=OFF \
    -DENABLE_TESTS=OFF

cmake --build uhd/host/build --parallel "$(nproc)"
cmake --install uhd/host/build

echo "$UHD_VARIANT" > "$output_dir/.uhd-built"
echo "UHD (uhd-oc $UHD_COMMIT, $UHD_VARIANT) installed to $output_dir"
