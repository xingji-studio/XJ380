#!/bin/sh
set -eu

if [ "$#" -ne 5 ] && [ "$#" -ne 6 ]; then
    echo "usage: $0 <iso-root> <bootx64.efi> <installer-kernel.krl> <installer-root.pak> <system-payload.pak>" >&2
    exit 2
fi

iso_root=$1
boot_efi=$2
kernel=$3
installer_root=$4
system_payload=$5
boot_files=${6-}
if [ -n "$boot_files" ]; then
    for f in "$boot_files/EFI/XJ380/BOOTX64.EFI" "$boot_files/EFI/XJ380/kernel.krl"; do
        if [ ! -f "$f" ]; then
            echo "missing independent boot file: $f" >&2
            exit 1
        fi
    done
fi
out_iso=XJ380-installer.iso
esp_img="$iso_root/EFI/BOOT/efiboot.img"

for f in "$boot_efi" "$kernel" "$installer_root" "$system_payload"; do
    if [ ! -f "$f" ]; then
        echo "missing installer input: $f" >&2
        exit 1
    fi
done

# Reject unbootable packages before touching staging or an existing ISO.
python3 "$(dirname "$0")/check_installer_payloads.py" "$installer_root" "$system_payload"

if ! command -v xorriso >/dev/null 2>&1; then
    echo "xorriso is required to build the UEFI installer ISO" >&2
    exit 1
fi
if ! command -v mcopy >/dev/null 2>&1 || ! command -v mmd >/dev/null 2>&1; then
    echo "mtools is required to build the UEFI installer ISO" >&2
    exit 1
fi
if ! command -v mkfs.vfat >/dev/null 2>&1; then
    echo "dosfstools mkfs.vfat is required to build the UEFI installer ISO" >&2
    exit 1
fi

rm -rf "$iso_root"
mkdir -p "$iso_root/EFI/BOOT"
cp -a "$boot_efi" "$iso_root/EFI/BOOT/BOOTX64.EFI"
index_metadata="$iso_root/system-index.metadata"
stream_index="$iso_root/system-index.pak"
python3 "$(dirname "$0")/make_installer_stream_index.py" prepare \
    --source "$system_payload" --output "$index_metadata"

payload_bytes=$(wc -c < "$boot_efi")
for f in "$kernel" "$installer_root" "$system_payload"; do
    payload_bytes=$((payload_bytes + $(wc -c < "$f")))
done
if [ -f "$index_metadata" ]; then
    # Include metadata plus a bounded worst-case source-extent table before
    # formatting; binding the index never moves the already copied data file.
    payload_bytes=$((payload_bytes + $(wc -c < "$index_metadata") + 65536 * 24))
fi
# Size by logical bytes, including sparse files. FAT tables grow with volume
# size, so reserve 2% plus 8 MiB rather than a fixed allowance for large media.
if [ -n "$boot_files" ]; then
    payload_bytes=$((payload_bytes + $(wc -c < "$boot_files/EFI/XJ380/BOOTX64.EFI") + $(wc -c < "$boot_files/EFI/XJ380/kernel.krl") + 65536))
fi
payload_mib=$(( (payload_bytes + 1048575) / 1048576 ))
esp_mib=$(( payload_mib + (payload_mib + 49) / 50 + 8 ))
if [ "$esp_mib" -lt 64 ]; then
    esp_mib=64
fi

dd if=/dev/zero of="$esp_img" bs=1M count="$esp_mib" status=none
mkfs.vfat -F 32 "$esp_img" >/dev/null
mmd -i "$esp_img" ::EFI ::EFI/BOOT ::installer
mcopy -i "$esp_img" "$iso_root/EFI/BOOT/BOOTX64.EFI" ::EFI/BOOT/BOOTX64.EFI
mcopy -i "$esp_img" "$kernel" ::installer/installer-kernel.elf
mcopy -i "$esp_img" "$installer_root" ::installer/installer-root.pak
mcopy -i "$esp_img" "$system_payload" ::installer/system-payload.pak
boot_index_flag=
if [ -n "$boot_files" ]; then
    mmd -i "$esp_img" ::installer/boot-files ::installer/boot-files/EFI ::installer/boot-files/EFI/XJ380
    mcopy -i "$esp_img" "$boot_files/EFI/XJ380/BOOTX64.EFI" ::installer/boot-files/EFI/XJ380/BOOTX64.EFI
    mcopy -i "$esp_img" "$boot_files/EFI/XJ380/kernel.krl" ::installer/boot-files/EFI/XJ380/kernel.krl
    boot_index_flag=--boot-files
fi
if [ -f "$index_metadata" ]; then
    python3 "$(dirname "$0")/make_installer_stream_index.py" bind \
        --source "$index_metadata" --image "$esp_img" --output "$stream_index" $boot_index_flag
    mcopy -i "$esp_img" "$stream_index" ::installer/system-index.pak
    rm -f "$index_metadata" "$stream_index"
fi

tmp_iso="${out_iso}.tmp.$$"
trap 'rm -f "$tmp_iso"' EXIT
trap 'exit 1' HUP INT TERM
# Share the FAT volume between El Torito optical boot and a GPT EFI System
# Partition for raw USB writes. Keep its bytes intact: the streaming index
# contains offsets relative to this volume, not to the outer ISO filesystem.
xorriso -as mkisofs \
    -iso-level 3 \
    -V XJ380_INSTALLER \
    -eltorito-alt-boot \
    -e EFI/BOOT/efiboot.img \
    -no-emul-boot \
    -efi-boot-part --efi-boot-image \
    -o "$tmp_iso" \
    "$iso_root" >/dev/null
mv -f "$tmp_iso" "$out_iso"

echo "$out_iso"
