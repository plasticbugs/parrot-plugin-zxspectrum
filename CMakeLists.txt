# ZX Spectrum: Plays ZX Spectrum games from disks, tapes and snapshots.
#
#   cmake -B build -G Ninja -DPICO_SDK_PATH=$HOME/pico-sdk
#   ninja -C build                     -> build/ZX.CVP
#
# and copy the .CVP into the card's /PLUGINS folder (docs/getting-started.md).
# Made by tools/new-plugin.py.
cmake_minimum_required(VERSION 3.13)
include(cmake/parrotcart.cmake)
project(zx_spectrum C CXX ASM)
parrotcart_init()

# The same source makes the same file, whenever and wherever it's built (your
# Mac today, GitHub's release build tomorrow): __DATE__ and __TIME__ come from
# SOURCE_DATE_EPOCH, fixed here (2026-12-30).
set(BUILD_EPOCH 1798588800)
set(CMAKE_C_COMPILER_LAUNCHER ${CMAKE_COMMAND} -E env SOURCE_DATE_EPOCH=${BUILD_EPOCH})
set(CMAKE_CXX_COMPILER_LAUNCHER ${CMAKE_COMMAND} -E env SOURCE_DATE_EPOCH=${BUILD_EPOCH})

set(FW ${CMAKE_CURRENT_LIST_DIR}/sdk/firmware/revc)
set(SMALL src/main.c src/pages.c src/store.c src/start.c src/catalog.c src/typist.c src/disk.c src/fdc.c src/snap.c src/tape.c)
add_executable(zx_spectrum ${SMALL} src/zx.c src/specz80.c src/zxvid.c src/zxsnd.c
               lib/ay8910/ay8910.c lib/ay2sn/ay2sn.c lib/arcade/arclist.c lib/arcade/arcdac.c ${FW}/sdk/swzip.c)
target_include_directories(zx_spectrum PRIVATE src lib lib/ay8910)
target_compile_options(zx_spectrum PRIVATE -Wall -Wextra)
# RAM is short (a Spectrum has 128K of its own, and 64K of ROMs): the files
# that needn't be fast are built small
set_source_files_properties(${SMALL} lib/ay2sn/ay2sn.c ${FW}/sdk/swzip.c ${FW}/sdplayer/fsro.c PROPERTIES COMPILE_OPTIONS "-Os")
set_source_files_properties(src/specz80.c src/zx.c src/zxsnd.c lib/ay8910/ay8910.c PROPERTIES COMPILE_OPTIONS "-O2")
parrotcart_frames(zx_spectrum CONTROLLER2 BACK_TO_BACK)     # the frame kernel, for lists back to back (the samples),
                                  # reading the console's controller 2 too (cvf_input2)

# The features (docs/features.md). Each one links its code, sets up the
# USB port with only what it needs, and puts its flag in the .CVP's USES:
#   PADS KEYBOARD MOUSE MIDI_IN   the USB port as a host, through a powered hub
#   MIDI_OUT                      the USB port as a MIDI device, on a computer
#   MIDI_TIMED                    with MIDI_IN or MIDI_OUT: MIDI sent on time
#   PSRAM                         the 8 MB PSRAM
#   CARD                          the card: files and saves (a plugin with
#                                 OPENS needs it to read its file)
# To add one later, add its word here and its code to src/main.c.
cvcart_features(zx_spectrum PADS KEYBOARD PSRAM CARD)

# The plugin (docs/plugin-rules.md): the ID is yours for good; the version
# is the release's tag without its v.
cvcart_plugin(zx_spectrum ID parrotcart.zxspectrum NAME "ZX Spectrum" VERSION 0.1.1 BY "Parrot Cart"
              ICON src/icon.txt README CART-README.md FILE ZX.CVP
              HOME "/ZX Spectrum" OPENS .tap .tzx .z80 .sna .dsk .ipf .szx .zip FILE_ICON src/file_icon.txt)
