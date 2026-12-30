# GobDump

<img src='./icon.png' width='100px' />

GobDump is a fork of SatDump, one of the best open-source satellite data processing software.
The goal of this fork is to have _more stable_ releases of v2 branch that will work on Windows no matter what, and I can write guides for it without worrying about breaking changes. It will also be used to test new features and decoders, mostly for my weather balloon experiments.

Code quality of new features will be abysmal compared to SatDump, but as long as they work and don't break anything, I don't care. I will also likely not merge all features to SatDump, if any at all.

A generic satellite data processing software.

If something is broken, please report it on the [GobDump issue tracker](https://github.com/MTalon63/GobDump/issues). GobDump reports should go there, not to the original SatDump project.

# Introduction

_Note : This is a very basic "how-to" skipping details and assuming some knowledge of what you are doing. For more details and advanced use cases, please see the [GobDump documentation](https://mtalon63.github.io/GobDump/)._

## GUI Version

### Processing recorded data

Quick-Start :

- Open the processing menu by selecting `File` > `Processing`
- Select the appropriate pipeline
- Select the input file (baseband, frames, soft symbols...)
- Set the appropriate input level (what type your input file is)
- Check settings shown below are right (such as sample rate)
- Press "Start"!

![Image showing the processing window](gui-menu.png)

![As described below](gui-processing.png)
_GobDump (1.0) demodulating a DVB-S2 baseband_

### Live processing or recording (directly from your SDR)

Quick-Start :

- Add a recorder by selecting `Add` > `Recorder`
- Select and start your SDR Device
- Choose a pipeline
- Start it, and done!

![GobDump as described below](gui-live-source.png)
_GobDump tuned to 103 MHz using a HydraSDR_

### Advanced mode

`Settings` has a general advanced-mode toggle. Off, it keeps the settings most people
need in front of you; on, it exposes the knobs that are only useful when something is
going wrong or being tuned:

- **Advanced settings**: the `Advanced Settings` header in `Settings` is a JSON tree
  editor for the `advanced_settings` block of `gobdump_cfg.json`: `default_buffer_size`
  (16 kB to 32 MB, the DSP buffer size), `stream_thread_nice` (nice level for the
  streaming threads) and `plutosdr_iio_buffer_count` (IIO buffers PlutoSDR asks the
  kernel for, 16 by default). They take effect the next time you press Start.
- **Recorder**: the recording panel shows the instantaneous and average write rate next
  to the accumulated size, plus what the selected baseband format should sustain at the
  current sample rate. A disk that cannot keep up is then visible while recording rather
  than when the file turns out short.
- **Radio telemetry**: USRP shows the RFIC temperature and RSSI, PlutoSDR shows the board
  identity and die temperature.
- **USRP overclocking**: the "Allow overclocking" switch only appears here; see the USRP
  section below.

#### Support bundle

`Settings` -> `Support Bundle` writes a zip with the settings, `main.db`, the log and
version information, ready to attach to a bug report. Credentials are stripped from it
first: EUMETSAT keys, the Space-Track login and similar values are stored in plain text,
so anything assigned to a password/token/key-like field is replaced with `***` on the way
out.

## CLI Version

![GobDump CLI initializing](cli-init.png)

### Offline processing

```
Usage : gobdump pipeline [pipeline_id] [input_level] [input_file] [output_file_or_directory] [additional options as required]
Extra options can be found by adding --help to the end of the command
Sample command :
gobdump pipeline metop_ahrpt baseband /home/user/metop_baseband.cs16 metop_output_directory --samplerate 6e6 --baseband_format cs16
```

You can find a list of Satellite pipelines and their parameters [Here](https://mtalon63.github.io/GobDump/Pipelines/).

### MSU-GS layer alignment (Elektro-L / Arktika-M)

MSU-GS VIS layers are aligned in-process at the end of the `elektro_rdas` and
`arktika_rdas` pipelines - no separate binary or OpenCV dependency. The three
detector layers are staggered along the scan, so the calibration seeds an ECC fit
with the 3606 / 1804 px offsets and refines the residual. It is kept in GobDump's
configuration directory (`rdas_aligner/<satellite>/config.json`), migrated from
older `rdas_aligner` files when present, and reused on later decodes; pass
`--recalibrate_aligner true` (or tick the checkbox in the MSU-GS decoder window)
to redo it.

An existing output directory can be (re)aligned without decoding again:

```
gobdump rdas_align [output_directory] --satellite L2 [--recalibrate]
```

This writes `MSUGS_VIS_Aligned` (or `MSUGS_VIS-1_Aligned` / `MSUGS_VIS-2_Aligned`
when the merge ROIs are unavailable), restores the raw products' channel
transforms in their `product.cbor` if they were lost, and updates the directory's
`dataset.json`.

For Elektro-L the RDAS slots are not plain 15-minute steps: the schedule is phase-locked
to 00:00 UTC plus `rdas_slot_offset_seconds`, a per-satellite offset (default -15 s), so
the same slot grid holds across days. `rdas_skip_xrit_slots` drops the slots at :14 and
:44 past every third hour, when the satellite is transmitting LRIT/HRIT rather than RDAS,
and the pass clamp has been raised to 4 hours so a continuous GEO downlink is extended in
place instead of being restarted at the next AOS. Both knobs live in the
autotrack/scheduler settings.

### Live processing

```
Usage : gobdump legacy live [pipeline_id] [output_file_or_directory] [additional options as required]
Extra options (examples. Any parameter used in modules or sources can be used here) :
  --samplerate [baseband_samplerate] --baseband_format [cf32/cs32/cs16/cs8/w8] --dc_block --iq_swap
  --source [airspy/rtlsdr/etc] --gain 20 --bias
As well as --timeout in seconds
Sample command :
gobdump legacy live metop_ahrpt metop_output_directory --source airspy --samplerate 6e6 --frequency 1701.3e6 --general_gain 18 --bias --timeout 780
```

You can find a list of all SDR Options [Here](https://mtalon63.github.io/GobDump/SDR_Options/). Run `gobdump sdr_probe` to get a list of available SDRs and their IDs.

### Recording

```
Usage : gobdump legacy record [output_baseband (without extension!)] [additional options as required]
Extra options (examples. Any parameter used in sources can be used here) :
  --samplerate [baseband_samplerate] --baseband_format [cf32/cs32/cs16/cs8/cu8/w16] --dc_block --iq_swap
  --source [airspy/rtlsdr/etc] --gain 20 --bias
As well as --timeout in seconds
Sample command :
gobdump legacy record baseband_name --source airspy --samplerate 6e6 --frequency 1701.3e6 --general_gain 18 --bias --timeout 780 --baseband_format cf32
```

# Documentation

The documentation is self-hosted from this repository and published at <https://mtalon63.github.io/GobDump/>. To preview it locally:

```bash
python -m pip install -r docs/requirements.txt
mkdocs serve
```

Then open <http://127.0.0.1:8000>. `make docs` builds the site and `make docs-serve` starts the preview server.

# Building / Installing

### Quick start (any platform)

There is a `Makefile` that wraps the whole CMake flow. On a machine with the
dependencies already installed, building is:

```bash
git clone -b ports https://github.com/MTalon63/GobDump.git
cd GobDump
make build        # configure (if needed) + build
make run          # build, then run the CLI
```

The **`-b ports`** branch matters: `master` does not contain the current work,
including the arm64/NEON support and the built-in RDAS layer alignment. No
submodules are needed for a normal build or for the documentation.

Useful `make` variables and targets (`make help` lists everything):

```bash
make BUILD_TYPE=Debug BUILD_DIR=build-debug   # debug build, separate tree
make JOBS=4                                   # limit parallelism
make CMAKE_ARGS='-DBUILD_GUI=OFF'             # pass extra CMake flags
make test                                     # build, then run ctest
make install                                  # install to CMAKE_INSTALL_PREFIX
make reconfigure                              # re-run CMake after changing options
make clean / make distclean                   # clean outputs / wipe the build dir
make deps                                     # dependencies (Setup-MSYS2.sh, build_deps.sh per platform)
```

The CMake commands below remain the canonical way to build; the `Makefile` only
saves typing. It passes `-DPLUGINS_ALL=ON` by default, since a normal dev build
wants the plugins.

#### Build options

| Option | Default | Notes |
|---|---|---|
| `BUILD_GUI` | `ON` | The `gobdump-ui` GUI |
| `BUILD_OPENCL` | `ON` | GPU accelerations |
| `BUILD_OPENMP` | `ON` | OpenMP |
| `BUILD_ZIQ` | `ON` | ZIQ recording compression |
| `BUILD_TESTING` | `OFF` | `ctest` test programs |
| `BUILD_TOOLS` | `OFF` | Extra tools programs |
| `BUILD_DOCS` | `OFF` | Doxygen docs |
| `ENABLE_I18N` | `ON` | Translations |
| `GOBDUMP_AUTO_BUILD_DEPS` | `ON` | Linux: build the bundled deps (uhd-oc, BirriaSDR) on first configure |

#### Profiling the DSP kernels

A self-contained profiler measures the DVB-S2 SIMD kernels against the scalar path and
against libvolk's dispatched kernels. It works on **any** platform - arm64 (NEON),
x86-64 (AVX2+FMA), or anywhere else (scalar + volk) - so you can compare machines:

```bash
bash tools/dvbs2_neon_profile/dvbs2_neon_profile.sh
```

It compiles the exact kernel bodies from `fir.cpp` and `clock_recovery_mm.cpp` into a
standalone benchmark (it never modifies the git tree) and reports best-of-N timings plus
a numeric comparison against the scalar path, so you can see both the speed and that the
result is unchanged. Environment knobs: `BENCH_N` (points per call), `BENCH_REPS`
(timing repetitions). Run from the repo root.

Reading the output: compare only rows from the same machine - absolute times are not
comparable across CPUs, but the ratios are. VOLK's SIMD kernels are already vectorized,
so a small win, or even a loss, is a realistic outcome here rather than a bug.

> **Building for your own machine vs. distributing:** a local (non-CI) build adds
> `-march=native`, so the resulting binaries only run on the CPU that built them. That
> is usually what you want, but do not ship those binaries. Building with the `CI`
> environment variable set (e.g. `CI=1 make build`) turns it off for portable output.

### Windows

Prebuilt installers and portable builds are on the [Releases](https://github.com/MTalon63/GobDump/releases)
page - no compilation necessary.

#### Building with MSYS2 (MinGW-w64 UCRT64)

Visual Studio is not required. From an **MSYS2 UCRT64** shell:

```bash
./windows/Setup-MSYS2.sh          # installs all dependencies (one time)
make build                        # or the equivalent CMake commands below
```

The equivalent CMake flow, if you prefer it explicit:

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DPLUGINS_ALL=ON
cmake --build build --parallel
```

_Note : the SDDC (RX666/RX888) plugin is unavailable on MinGW, as it depends on the MSVC-only Cypress CyAPI library._

### macOS

Dependency-free macOS builds are on the [Releases](https://github.com/MTalon63/GobDump/releases) page.

General build instructions (Homebrew is required):

```bash
# Install build tools and dependencies
brew install cmake ninja dylibbundler libtool autoconf automake meson orc libxml2 zlib \
             portaudio boost volk libomp glfw fftw jemalloc zstd armadillo hdf5 \
             sqlite3 pkg-config protobuf grpc cpptrace

# Clone GobDump
git clone -b ports https://github.com/MTalon63/GobDump.git
cd GobDump

# Build the dependencies GobDump builds from source (not from Homebrew)
macOS/build_deps.sh
macOS/build_nng.sh   # NNG 1.x; Homebrew's nng 2.x removed the 1.x headers

# Build
make build        # or: cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DPLUGINS_ALL=ON && cmake --build build --parallel
make run          # CLI;  make ui  for the GUI
```

To produce a bundle (`.app` / `.dmg`), configure with `-DBUNDLING_MODE=ON` and run
`macOS/bundle.sh`; the result lands in `MacApp/`.

### Linux

Building from source is recommended. Prebuilt `.deb` packages are produced for
Ubuntu by CI.

---

<details>

<summary>Install Dependencies - Debian, Ubuntu, and other Debian-based distros</summary>

```bash
# Required
sudo apt install git build-essential cmake ninja-build pkgconf libfftw3-dev libpng-dev \
                 libtiff-dev libjemalloc-dev libcurl4-openssl-dev libsqlite3-dev
sudo apt install libvolk-dev       # If this package is not found, use libvolk2-dev or libvolk1-dev
sudo apt install libnng-dev        # If this package is not found, follow the NNG instructions below
sudo apt install libsecret-1-dev   # Required: credentials go to the OS keyring, configure fails without it

sudo apt install ocl-icd-opencl-dev opencl-headers

# (Optional)
sudo apt install libglfw3-dev libdbus-1-dev                      # Only if you want to build the GUI Version
sudo apt install portaudio19-dev                                  # Only if you want audio output
sudo apt install libzstd-dev                                      # Only if you want to build with ZIQ Recording compression
sudo apt install libhdf5-dev                                      # Only if you want official product support (ex, EUMETSAT)
sudo apt install librtlsdr-dev libhackrf-dev libairspy-dev libairspyhf-dev   # Libraries required for live processing
sudo apt install libad9361-dev libiio-dev                         # For ADALM-Pluto, PlutoPlus, AntSDR and other AD9361-based SDRs
sudo apt install libbladerf-dev                                   # For BladeRF
sudo apt install libomp-dev                                       # Shouldn't be required in general, but in case you have errors with OMP
sudo apt install intel-opencl-icd                                 # Enables OpenCL for Intel Integrated Graphics
sudo apt install mesa-opencl-icd                                  # For AMD Radeon cards *BEFORE series 5000*; newer cards need the official AMD drivers
sudo apt install libarmadillo-dev
sudo apt install libboost-all-dev libusb-1.0-0-dev python3-mako   # For USRP and BirriaSDR (used by linux/build_deps.sh)

# One-liner to install all dependencies:
sudo apt install git build-essential cmake ninja-build pkgconf libfftw3-dev libpng-dev \
                 libtiff-dev libjemalloc-dev libcurl4-openssl-dev libvolk-dev libnng-dev \
                 ocl-icd-opencl-dev opencl-headers \
                 libglfw3-dev zenity portaudio19-dev libzstd-dev libhdf5-dev librtlsdr-dev \
                 libhackrf-dev libairspy-dev libairspyhf-dev libad9361-dev libiio-dev \
                 libbladerf-dev libomp-dev intel-opencl-icd mesa-opencl-icd \
                 libdbus-1-dev libarmadillo-dev libsqlite3-dev libsecret-1-dev
```

</details>
<details>

<summary>Install Dependencies - Red-Hat-based systems</summary>

```bash
sudo dnf install git cmake ninja-build g++ fftw-devel volk-devel libpng-devel jemalloc-devel \
                 libtiff-devel nng-devel curl-devel sqlite-devel libsecret-devel
sudo dnf install ocl-icd opencl-headers

# (Optional)
sudo dnf install glfw-devel zenity dbus-devel                       # Only if you want to build the GUI Version
sudo dnf install portaudio-devel                                    # Only if you want audio output
sudo dnf install libzstd-devel                                      # Only if you want to build with ZIQ Recording compression
sudo dnf install hdf5-devel                                         # Only if you want official product support (ex, EUMETSAT)
sudo dnf install rtl-sdr-devel hackrf-devel airspyone_host-devel    # Libraries required for live processing
sudo dnf install libomp-devel                                       # Shouldn't be required in general, but in case you have errors with OMP
sudo dnf install intel-opencl                                       # Enables OpenCL for Intel Integrated Graphics
```

</details>
<details>

<summary>Install Dependencies - Alpine-based systems</summary>

```bash
# Adding the testing repository is required for libvolk-dev.
# You need to build libnng from source, see below.
sudo apk add git cmake ninja make g++ pkgconf fftw-dev libvolk-dev libpng-dev \
             jemalloc-dev tiff-dev curl-dev sqlite-dev libsecret-dev
sudo apk add opencl-dev

# (Optional)
sudo apk add glfw-dev zenity dbus-dev                  # Only if you want to build the GUI Version
sudo apk add portaudio-dev                             # Only if you want audio output
sudo apk add zstd-dev                                  # Only if you want to build with ZIQ Recording compression
sudo apk add hdf5-dev                                  # Only if you want official product support (ex, EUMETSAT)
sudo apk add librtlsdr-dev hackrf-dev airspyone-host-dev airspyhf-dev  # Libraries required for live processing
```

</details>
<details>

<summary>Install Dependencies - Gentoo</summary>

```bash
# Assumes you already have gcc, g++, pkgconf, and cmake installed.
#
# NOTE: You will need to build nng yourself. See below for details.
#       Some SDR sources, such as AirSpy, also need to be built from
#       source if needed.

sudo emerge --ask dev-vcs/git sci-libs/fftw dev-libs/jemalloc sci-libs/volk \
                  media-libs/libpng media-libs/tiff net-misc/curl dev-db/sqlite

sudo emerge --ask app-crypt/libsecret    # Required: credentials go to the OS keyring

sudo emerge --ask media-libs/glfw gnome-extra/zenity sys-apps/dbus          # Only if you want to build the GUI Version
sudo emerge --ask media-libs/portaudio                                      # Only if you want audio output
sudo emerge --ask app-arch/zstd                                             # Only if you want to build with ZIQ Recording compression
sudo emerge --ask sci-libs/hdf5                                             # Only if you want official product support (ex, EUMETSAT)
sudo emerge --ask net-wireless/rtl-sdr                                      # RTL-SDR Support
sudo emerge --ask net-libs/libhackrf                                        # HackRF Support
sudo emerge --ask net-wireless/bladerf                                      # bladeRF Support
sudo emerge --ask net-libs/libiio net-libs/libad9361-iio                    # For ADALM-Pluto, PlutoPlus, AntSDR and other AD9361-based SDRs
sudo emerge --ask dev-libs/opencl-icd-loader                                # OpenCL Support, Optional, but recommended
```

</details>
<details>

<summary>Install Dependencies - openSUSE</summary>

```bash
sudo zypper install git gcc-c++ cmake ninja pkgconf fftw3-devel libpng-devel \
                    libtiff-devel jemalloc-devel libcurl-devel volk-devel \
                    nng-devel sqlite3-devel libsecret-devel
sudo zypper install opencl-headers libOpenCL1

# (Optional)
sudo zypper install libglfw-devel zenity dbus-1-devel                       # Only if you want to build the GUI Version
sudo zypper install portaudio-devel                                        # Only if you want audio output
sudo zypper install libzstd-devel                                          # Only if you want to build with ZIQ Recording compression
sudo zypper install hdf5-devel                                             # Only if you want official product support (ex, EUMETSAT)
sudo zypper install rtl-sdr-devel hackrf-devel airspy-devel airspyhf-devel  # Libraries required for live processing
sudo zypper install libad9361-iio-devel libiio-devel                       # For ADALM-Pluto, PlutoPlus, AntSDR and other AD9361-based SDRs
sudo zypper install bladeRF-devel                                          # For BladeRF
sudo zypper install libomp-devel                                           # Shouldn't be required in general, but in case you have errors with OMP
sudo zypper install intel-opencl                                           # Enables OpenCL for Intel Integrated Graphics
sudo zypper install Mesa-libOpenCL                                         # For AMD Radeon cards *BEFORE series 5000*; newer cards need the official AMD drivers
```

</details>

---

Credential storage: passwords (EUMETSAT, etc.) are kept in the OS keyring through
libsecret, so `libsecret-1-dev` / `libsecret-devel` / `libsecret-dev` is **required** on
Linux and BSD - configure stops with a pkg-config error without it. Windows uses the
Credential Manager and macOS the Keychain, nothing extra to install there. The keyring
service itself (gnome-keyring, KWallet with the Secret Service interface) has to be running
in your session; without one the keyring calls fail and the secret falls back to plaintext
in `settings.json` (the GUI warns about it in its log).

---

If nng is not available for your distro, you will have to build it from source:

```bash
git clone https://github.com/nanomsg/nng.git -b v1.9.0
cd nng
mkdir build && cd build
cmake -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=ON -DCMAKE_INSTALL_PREFIX=/usr ..
make -j4
sudo make install
cd ../..
rm -rf nng
```

---

#### Build GobDump (Linux)

```bash
git clone -b ports https://github.com/MTalon63/GobDump.git
cd GobDump

make build   # or: cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DPLUGINS_ALL=ON && cmake --build build --parallel

# To run without installing, symlink the runtime data next to the binary
cd build
ln -sf ../pipelines .
ln -sf ../resources .
ln -sf ../gobdump_cfg.json .
cd ..

# To install system-wide instead
sudo make install

# Run
make run     # CLI;  make ui  for the GUI
```

Add `-DBUILD_GUI=OFF` if you do not want the GUI. MSU-GS layer alignment is
built into GobDump - no external binary or OpenCV dependency.

### Android (building the APK)

The prebuilt APKs come from CI - see the Android section further down, which also lists
which SDRs work there. This is only for building your own. The native dependencies are
built once, then the APK:

```bash
cd android/deps && ./build.sh          # needs ANDROID_HOME with NDK 25.2.9519653
cd .. && ./gradlew assembleRelease     # -> app/build/outputs/apk/release/app-release-unsigned.apk
```

The APK comes out unsigned; sign it with your own key before installing
(`apksigner sign --ks … app-release-unsigned.apk`).

#### USRP / Ettus hardware (all platforms)

Every platform builds the same UHD: [uhd-oc](https://github.com/MothMaux/uhd-oc), a
B210-oriented fork of UHD 4.9, with GobDump's UHD patches applied on top (B200 hotplug
handling, coalesced FX3 firmware loading, and AD9361 filter fixes). One driver
everywhere is deliberate - the "Allow overclocking" switch below means the same thing
on Linux, Windows, macOS and Android, and a B2xx behaves the same whichever of them you
run.

The patch fixes a real failure: the stock library aborts the whole process when a B2xx
is unplugged and cannot reliably reopen it afterwards (upstream issue
[#803](https://github.com/EttusResearch/uhd/issues/803)). It lives in
[patches/uhd-4.10-b200-hotplug.patch](patches/uhd-4.10-b200-hotplug.patch); the "4.10"
in the name is historical, since it applies to the fork's 4.9 base as well, and stock
Ettus 4.10 is no longer built at all.

The dependency scripts apply it automatically, so there is nothing extra to do:

| Platform | How UHD gets built |
|---|---|
| Windows | `windows/build_deps.ps1` clones, patches and builds uhd-oc |
| macOS | `macOS/build_deps.sh` clones, patches and builds uhd-oc (pinned to a commit) |
| Linux | built automatically by the first CMake configure (`linux/build_deps.sh` is run for you); disable with `-DGOBDUMP_AUTO_BUILD_DEPS=OFF` |
| Android | `android/deps/build.sh` builds Boost and [uhd-oc](https://github.com/MothMaux/uhd-oc) for `arm64-v8a` only |

On Linux uhd-oc is built into `deps/` on the first configure (needs
`libboost-all-dev libusb-1.0-0-dev python3-mako`; run `linux/build_deps.sh`
manually to see its output). It is also installed into the package
(`lib/gobdump`), so packaged builds always run the patched driver. Delete `deps/`
to force a rebuild; pass `-DGOBDUMP_AUTO_BUILD_DEPS=OFF` to build against the
system `libuhd` instead (hot-unplug safety is then not guaranteed). To compare against a stock
UHD, delete `deps/` and run the script with `GOBDUMP_UHD_NO_PATCH=1`, which
builds the same version without the patch; the marker in `deps/.uhd-built`
records which of the two is installed and the script refuses to reuse the wrong
one.

Firmware/FPGA images are not part of libuhd, and they are not part of GobDump either.
Because UHD is built from source into `deps/`, no `uhd-host` package sits behind it and
nothing populates `/usr/share/uhd/images` for it - on Windows and macOS no such package
exists at all. So the images have to be fetched once by hand: Settings -> USRP SDR can
download the Ettus firmware and FPGA images (or a clone's bitstream) into the app's
images directory, or you run `uhd_images_downloader` from any UHD install and keep the
result wherever you like.

UHD looks in `UHD_IMAGES_DIR` first, then in the images directory of the prefix it was
built for, which for the bundled build is `deps/share/uhd/images`. If you keep the files
anywhere else, point the "UHD Images Path" setting in Settings -> USRP SDR at that
directory; without the images the board enumerates but stays in its bootloader, since
there is no firmware for UHD to upload. A genuine B210 needs `usrp_b200_fw.hex` and its
`b210_fpga.bin`; a clone needs its own bitstream instead, as it differs from Ettus'.

uhd-oc's AD9361 driver allows clocks up to 122.88 MSPS (it was developed and tested
on a LibreSDR clone), which is what makes the higher sample rates reachable over
USB 3; Ettus caps the AD9361 well below that. The "Allow overclocking" switch lives
in Settings -> USRP SDR. Overclocking is off by default and only shown in advanced mode, where
the same panel also reports the RFIC temperature and RSSI. Overclocking is at your own risk -
Analog Devices and Ettus both warn about degraded performance and possible damage, and the
genuine B210 is only stable to roughly 75 MSPS.

To build against your own checkout - for example a port of that fork onto a newer
UHD, with the bionic and hotplug changes already applied - set `UHD_OC_SRC` to its
path when running `android/deps/build.sh`. The script then skips the clone and the
patches and builds that tree.

On Android there is no system-wide image directory at all: UHD is pointed at
`Android/data/eu.mrtalon.gobdump/files/uhd_images`, which the downloader fills and which
you can also copy into over MTP, or with
`adb push usrp_b200_fw.hex b210_fpga.bin /sdcard/Android/data/eu.mrtalon.gobdump/files/uhd_images/`.
If you keep the images elsewhere on the phone, set "UHD Images Path" to that folder.

Android also has to be told to let the app use the device: the usual USB
permission dialog appears the first time a USRP is probed, and the SDR list
refreshes once permission is granted. Note that a phone acts as a USB 2.0 host
in most cases, which limits B2xx streaming to roughly 8 Msamples/s, and a B210
needs its own 6 V supply rather than bus power. Does not apply to LibreSDR B2x0, as they are
powered with USB-C only.

#### BirriaSDR / MT7921AU hardware (Windows, Linux, macOS)

BirriaSDR (MediaTek MT7921AU / MT7925 WiFi 6E dongles) is not packaged anywhere
either, so the dependency scripts build
[MTalon63's fork](https://github.com/MTalon63/BirriaSDR) at its `gobdump-dep`
branch into the same `deps/` prefix uhd-oc uses:
`windows/Setup-MSYS2.sh`, `windows/build_deps.ps1`, `linux/build_deps.sh` and
`macOS/build_deps.sh` all do it, and on Linux the first CMake configure runs that
script for you.

The plugin (`PLUGIN_BIRRIASDR_SDR_SUPPORT`, on by default) only needs the library
to be findable: when it is missing, configure prints
`BirriaSDR Library could not be found! Not building.` and the rest of GobDump
builds normally. The MSVC ARM64 installer ships without this SDR source (that dep
set has no libusb). Delete `deps/` to pick up a newer `gobdump-dep`.

### Raspberry Pi

Same as the Linux instructions above. On a Raspberry Pi 3 (any revision) or older, use
`make JOBS=1` **otherwise the system will crash** from running out of memory.

### Android

Android APKs are built by the GobDump CI and attached to the [GobDump Releases](https://github.com/MTalon63/GobDump/releases) page (including nightly builds).
They are `arm64-v8a` builds and need Android 8.0 or newer on a device that can act as a
USB host (OTG), which is what lets a dongle or a USRP be plugged in at all.

Do keep in mind that while pretty much all features perfectly function on Android, there may be some limitations (either due to the hardware) in some places. For example, not all SDR Devices can be used.
Supported SDR devices are :

- RTL-SDR, including the Blog V3, V4 and V4L
- Airspy
- AirspyHF
- HydraSDR
- LimeSDR Mini
- HackRF
- USRP
- PlutoSDR

#### PlutoSDR over the network

PlutoSDR (and compatible AD936x devices such as PlutoPlus, AntSDR and LibreSDR) can be used
over a network link instead of USB. Direct USB mode is preferred where it's available - it
needs no network gadget or DHCP setup and works like any other USB SDR. When you do use a
network link from the Android app, two things to know:

- **Network/Ethernet adapter:** Android only brings an Ethernet interface up via DHCP, so the
  link needs a DHCP server. A direct phone-to-Pluto cable has none, so in practice you run a
  DHCP server on the Pluto itself.
- **"PlutoSDR IP over USB":** the Pluto's USB network gadget must be set to **NCM** or **ECM** mode. In
  RNDIS mode the interface is not exposed to the app. The Pluto then presents a USB-Ethernet
  interface that is reached through the network (IP) path, not as a USB SDR.

In both cases, pick the `PlutoSDR IP` source entry and set the address (default `192.168.2.1`),
plus the port if the device uses a non-default iiod port.

### Docker

Building and running under docker is a nice way to separate the build environment and libraries from the host OS.
The build process is a multistage build that uses two images, one with the -dev packages and another for the runtime.
This means that the runtime image can be kept smaller, although the disk space is still needed to complete the build.

To match the system user for the shared files get the same owner, set these in `.env` before building the image.
The user inside the container will always be named `satdump`, but the uid and gid will match the system user.

```bash
# set the current uid and gid
printf "HOST_UID: $(id -u)\nHOST_GID: $(id -g)\n" > .env

# create the shared directory
mkdir -p srv

# Build the images with compose, 8 parallel
docker compose build --build-arg CMAKE_BUILD_PARALLEL_LEVEL=8

# Launch a shell inside the container/service
docker compose run --rm -it satdump
```

The command that is started inside the container can either be specified at the end on the commandline mentioned above,
or put in the `.env` with for example `COMMAND: satdump_sdr_server`. If you want to run the sdr server in the background
and have it start automatically on boot, simply launch the container with `docker compose up -d` and check the logs with
`docker compose logs -f`

#### X11 under docker

To use the `gobdump-ui` under docker you need to make a few changes.
It is possible to run this on WSL2 as well, change the source to `/run/desktop/mnt/host/wslg/.X11-unix` instead.
In the [docker-compose.yml](docker-compose.yml) you need to uncomment a few lines and make it looks like this:

```yaml
- type: "bind"
  source: "/tmp/.X11-unix"
  target: "/tmp/.X11-unix"
```

If the user in the container is not authorized for X11, you will probably get this error message:
`Authorization required, ...`
This is due to the ACL controlling access to your screen.
There's several ways to solve this, a few very broad and insecure, but the following should be acceptable on a non-shared system.

On the host, run: `xhost +local:docker` , then to start the ui: `docker compose run --rm -it satdump gobdump-ui`
