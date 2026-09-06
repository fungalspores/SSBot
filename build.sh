#!/bin/bash
set -e

export DEVKITPRO=/opt/devkitpro
export DEVKITA64=$DEVKITPRO/devkitA64
export LIBNX=$DEVKITPRO/libnx
export PORTLIBS=$DEVKITPRO/portlibs/switch
export PATH=$DEVKITA64/bin:$PORTLIBS/bin:$PATH

cd /project
mkdir -p build

PKG_FLAGS=$(PKG_CONFIG_PATH=$PORTLIBS/lib/pkgconfig \
    aarch64-none-elf-pkg-config --cflags sdl2 SDL2_image 2>/dev/null)

PKG_LIBS=$(PKG_CONFIG_PATH=$PORTLIBS/lib/pkgconfig \
    aarch64-none-elf-pkg-config --libs sdl2 SDL2_image 2>/dev/null)

CXXFLAGS="-I$LIBNX/include -I$PORTLIBS/include $PKG_FLAGS \
    -D__SWITCH__ \
    -march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE \
    -fno-rtti -fno-exceptions \
    -std=c++17 -O2 -g \
    -ffunction-sections -fdata-sections"

LDFLAGS="-specs=$LIBNX/switch.specs \
    -march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE -g \
    -Wl,--gc-sections"

LIBS="$PKG_LIBS \
    -lSDL2_gfx -lcurl \
    -lmbedtls -lmbedx509 -lmbedcrypto \
    -lturbojpeg -lpng -lwebp -lz -lm -lnx"

echo "Compiling source/main.cpp..."
aarch64-none-elf-g++ $CXXFLAGS -c source/main.cpp -o build/main.cpp.o

echo "Linking..."
aarch64-none-elf-g++ $LDFLAGS \
    build/main.cpp.o \
    -L$PORTLIBS/lib -L$LIBNX/lib \
    $LIBS \
    -o build/ssbot.elf

echo "Creating NACP..."
nacptool --create "SSBot" "fungalspores" "2.2" build/ssbot.nacp

echo "Packing NRO..."
elf2nro build/ssbot.elf ssbot.nro --icon=icon.jpg --nacp=build/ssbot.nacp --romfsdir=romfs

echo ""
echo "Done! ssbot.nro — $(du -h ssbot.nro | cut -f1)"
echo "Install: copy ssbot.nro to sdmc:/switch/ssbot/"
echo "Config:  create sdmc:/switch/ssbot/config.txt"
echo "         OR configure via WiFi browser on port 7777"
