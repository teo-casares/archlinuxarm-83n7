# Surface Laptop Ultra RGB camera probe

This manual diagnostic powers the OV02C10, links it to the existing N1X receiver skeleton and exercises the sensor's stream control. It was tested on the Microsoft Surface Laptop Ultra with Omarchy 7.3.0-47 on arm64.

Build in this directory with the running kernel's headers installed, then run the bounded test. It uses the in-tree ov02c10 module, v4l-utils and udevadm.

```sh
make -C /lib/modules/$(uname -r)/build M="$PWD" W=1 modules
sudo ./probe
```

The probe claims the privacy LED before enabling the sensor rails and MCLK gate. The sensor driver controls reset. The GPIO roles come from CAMF on the Surface, and the Windows front-camera INF identifies CSI port 0. All three Surface Windows sensor packages examined describe a 12 MHz input. Their OV02C10 register tables select the two-lane mode and 1920×1080 output. The stock Linux driver expects 19.2 MHz and describes 1928×1092 pixels. The board module can present either clock rate for comparison.

The test checks the sensor's stream-control register and samples its 8-bit frame counter at 0x483f while streaming and in standby. The address comes from the Surface OV02C10 descriptor. The stock driver averaged about 19 frames per second. With the Surface PLL settings (below), three runs counted 46 frames over 1.53–1.56 seconds, around 30 fps. The counter stayed at zero in standby. The receiver's lane rate and the image contents still need independent validation.

## Test the Surface clock settings

Use the OV02C10 source corresponding to the running kernel. Set `sensor_source` to the path to its `drivers/media/i2c/ov02c10.c`. From this directory, build and test a temporary copy:

```sh
sensor_build=$(mktemp -d)
cp "$sensor_source" "$sensor_build/ov02c10.c"
patch -d "$sensor_build" -p1 < ov02c10-surface-clock.patch
echo 'obj-m := ov02c10.o' > "$sensor_build/Kbuild"
make -C /lib/modules/$(uname -r)/build M="$sensor_build" W=1 modules
sudo ./probe --surface-timing "$sensor_build/ov02c10.ko"
```

The alternate profile uses the Linux output geometry and the Surface two-lane clock settings. It also tests that the measured rate is within 28–32 fps. The script unloads the temporary modules and restores the previous stock module state. The five camera GPIOs returned low after testing.

## Remaining capture work

The receiver currently describes connectivity. Its source pad has no DMA consumer. A capture driver must enable the N1X camera domain and clocks, program the CSI receiver, and deliver buffers through CAMSV. The stream-control readback does not measure frames on the wire.

On this Surface the SENI and ISP1 ACPI power methods have empty bodies. ISP1 has an IOMMU group and firmware describes CAMSV A/B/E register ranges. Linux exposes no camera generic power domain. The candidate MT6991 power-voter ranges in the Yoga port are absent from the Surface firmware resource map. Confirm their ownership and access sequence on this board before attempting live MMIO.

On this Surface, the Windows SENINF driver requests power from the camera system device. The receiver opens interface `f2f21a89-0bef-4e42-b8ad-e74e2badd446`. The installed Windows registry associates that interface with `ACPI\NVDA2801`, and the `nvCamsys` INF binds to the same ID. The receiver sends a domain ID and an on/off flag. The CAMSYS handler forwards a 256-byte message and waits for completion.

The Surface camera SSDT identifies the mailbox through ISP1 device-specific method `efbc31ec-204e-48c1-99f6-2f2afb3a2b00`. Function 1 selects resource 48, the 4 KiB window at `0x31160000`. Function 2 selects resource 60, ACPI interrupt `0x322` (802). These are indices in the combined ACPI resource list. The Windows CAMSYS INF assigns status offsets `0x100` and `0x104`. This identifies a firmware-mediated route worth testing before accessing power registers from the related phone SoC. These results came from offline inspection of the Surface SSDT, registry and driver packages (SENINF 2.12.0.0 and CAMSYS 2.22.0.0).

See the [receiver power investigation](../../yoga-9n/reports/report-20261121-1432-windows-camera-power.md) for the candidate controller and its relationship to the MediaTek sources.
