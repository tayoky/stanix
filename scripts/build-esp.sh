#!/bin/sh
# script to build the EFI System Partition (ESP)

set -e
LIMINE_DIR="$TOOLS_DIR/tool-limine-binaries/share/limine"
ESP_ROOT="$BUILD_DIR/esp"

mkdir -p "$ESP_ROOT/EFI/BOOT/"
for FILE in BOOTAA64.EFI BOOTIA32.EFI BOOTLOONGARCH64.EFI BOOTRISCV64.EFI BOOTX64.EFI ; do
    cp -Pf -p "$LIMINE_DIR/$FILE" "$ESP_ROOT/EFI/BOOT"
done

# copy boot files
cp -Pf -p -r "$SYSROOT/boot" "$ESP_ROOT"

cp "$BUILD_DIR/initrd.tar" "$ESP_ROOT/boot"
