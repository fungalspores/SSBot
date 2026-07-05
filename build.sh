#!/bin/bash
set -e
export DEVKITPRO=/opt/devkitpro
export DEVKITA64=$DEVKITPRO/devkitA64
export LIBNX=$DEVKITPRO/libnx
export PORTLIBS=$DEVKITPRO/portlibs/switch
export PATH=$DEVKITA64/bin:$PORTLIBS/bin:$PATH
cd /project && mkdir -p build
C=$(PKG_CONFIG_PATH=$PORTLIBS/lib/pkgconfig aarch64-none-elf-pkg-config --cflags sdl2 SDL2_image 2>/dev/null)
L=$(PKG_CONFIG_PATH=$PORTLIBS/lib/pkgconfig aarch64-none-elf-pkg-config --libs sdl2 SDL2_image 2>/dev/null)
aarch64-none-elf-g++ -I$LIBNX/include -I$PORTLIBS/include $C -D__SWITCH__ -march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE -fno-rtti -fno-exceptions -std=c++17 -g -O2 -ffunction-sections -c source/main.cpp -o build/main.cpp.o
aarch64-none-elf-g++ -specs=$LIBNX/switch.specs -march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE -g build/main.cpp.o -L$PORTLIBS/lib -L$LIBNX/lib $L -lSDL2_gfx -lcurl -ljson-c -lmbedtls -lmbedx509 -lmbedcrypto -lturbojpeg -lpng -lwebp -lz -lm -lnx -o build/ssbot.elf
nacptool --create "SSBot" "@fspores" "1.0" build/ssbot.nacp
elf2nro build/ssbot.elf ssbot.nro --icon=icon.jpg --nacp=build/ssbot.nacp
ls -la ssbot.nro
