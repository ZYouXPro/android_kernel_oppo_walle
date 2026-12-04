# OnePlus 9RT Android kernel

Linux 6.18.32 for the OnePlus 9RT (codename Martini, MT2110, Qualcomm SM8350).
This repository tracks the Android kernel port at the r158 bring-up snapshot.

The base is Android Common Kernel commit
[ff4a6c3bb0f4](https://android.googlesource.com/kernel/common/+/ff4a6c3bb0f471a9dd186293a47b62c83829b97d).
The initial Git commit imports that source snapshot. The following commit records
the device changes present in the local r158 build. See [COPYING](COPYING) and the
source files for license and attribution information.

## Build

Use a Linux host with Clang/LLVM 19, GNU make, the tools listed in the
[kernel build requirements](Documentation/process/changes.rst), and the Rust tools
described in the [Rust quick start](Documentation/rust/quick-start.rst).
The original r158 build used Clang 19.1.7 and Rust 1.85.1.

Run from the root of the checkout:

    make O=out ARCH=arm64 LLVM=-19 LOCALVERSION= martini_defconfig
    make O=out ARCH=arm64 LLVM=-19 LOCALVERSION= -j"$(nproc)" Image
    make O=out ARCH=arm64 LLVM=-19 LOCALVERSION= qcom/sm8350-oneplus-martini.dtb

The kernel output is at out/arch/arm64/boot/Image. This configuration builds the
kernel without embedding a device-specific initramfs or firmware. For a device
build, provide the initramfs and any firmware files locally through
CONFIG_INITRAMFS_SOURCE, CONFIG_EXTRA_FIRMWARE, and CONFIG_EXTRA_FIRMWARE_DIR.
The [r158 firmware list](Documentation/android/martini-r158-firmware.txt) records
the original paths relative to the firmware root. The original Android boot
image was packaged separately with the target ROM ramdisk and bring-up policy.

The r158 boot handoff uses the embedded DTB in
arch/arm64/kernel/martini-stage-dtb.inc. The corresponding DTS is available at
arch/arm64/boot/dts/qcom/sm8350-oneplus-martini.dts. When changing that DTS,
build the DTB and refresh the embedded include before rebuilding the kernel:

    python3 - out/arch/arm64/boot/dts/qcom/sm8350-oneplus-martini.dtb <<'PY'
    from pathlib import Path
    import sys

    dtb = Path(sys.argv[1]).read_bytes()
    target = Path("arch/arm64/kernel/martini-stage-dtb.inc")
    lines = (
        "\t" + ", ".join(f"0x{byte:02x}" for byte in dtb[offset:offset + 12]) + ",\n"
        for offset in range(0, len(dtb), 12)
    )
    target.write_text("".join(lines), encoding="ascii")
    PY

## Status

- Earlier revisions booted ColorOS on MT2110 and displayed the Android UI on
  the physical panel. The tree includes the display, KGSL, USB, battery and
  other device bring-up changes through r158.
- r157 booted on the test device and started the SLPI, CDSP, and WLAN firmware.
  Wi-Fi still required the board calibration file.
- r158 adds the stock WLAN board-calibration input and modem start after the
  firmware partition is available. The r158 boot image was built and verified
  locally. Its on-device Wi-Fi and SIM behavior remains to be verified.
- Replug recovery, charging, thermal behavior, audio, sensors, and camera
  remain bring-up work.

See [Android Common Kernel contribution notes](Documentation/android/common-kernel-contributing.md)
for the upstream submission process.
