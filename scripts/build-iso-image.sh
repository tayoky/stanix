#!/bin/sh
# build an iso image from a sysroot

set -e
LIMINE_DIR="$TOOLS_DIR/tool-limine-binaries/share/limine"
IMAGE_DIR="$BUILD_DIR/images"
ISO_IMAGE="$IMAGE_DIR/stanix.iso"
mkdir -p "$IMAGE_DIR"

xorriso -as mkisofs -R -r -J -graft-points -b "/boot/limine/limine-bios-cd.bin"\
	-no-emul-boot -boot-load-size 4 -boot-info-table \
	-apm-block-size 2048 --efi-boot "/boot/limine/limine-uefi-cd.bin" \
	-efi-boot-part --efi-boot-image --protective-msdos-label \
	-V "STANIX" -copyright "/usr/share/doc/COPYING.txt" \
	"/boot/initrd.tar"="$BUILD_DIR/initrd.tar" \
	"$SYSROOT" -o "$ISO_IMAGE"

limine bios-install "$ISO_IMAGE"
