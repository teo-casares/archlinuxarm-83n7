# Surface Laptop Ultra RGB camera probe

This manual diagnostic powers the OV02C10, links it to the existing N1X receiver skeleton and exercises the sensor's stream control. It was tested on the Microsoft Surface Laptop Ultra with Omarchy 7.3.0-47 on arm64.

Build in this directory with the running kernel's headers installed, then run the bounded test. It uses the in-tree ov02c10 module, v4l-utils and udevadm.

```sh
make -C /lib/modules/$(uname -r)/build M="$PWD" W=1 modules
sudo ./probe
```

The probe claims the privacy LED before enabling the sensor rails and MCLK gate. The sensor driver controls reset. The GPIO roles come from CAMF on the Surface, and the Windows front-camera INF identifies CSI port 0. All three Surface Windows sensor packages examined describe a 12 MHz input. Their OV02C10 register tables select the two-lane mode and 1920×1080 output. The stock Linux driver expects 19.2 MHz and describes 1928×1092 pixels. The board module can present either clock rate for comparison.

During streaming the probe reads the sensor’s 16-bit output width and height at 0x3808 and 0x380a and compares them with the active V4L2 format. Both clock profiles returned 1928×1092. The test enables the sensor’s color bars through V4L2, checks the pattern bits at 0x4503 and samples its 8-bit frame counter at 0x483f while streaming. It then disables the pattern, verifies the enable bit cleared, and checks the counter again in standby. With Surface timing, the sensor advanced 47 frames in 1.557 s during the color-bar test. Receiving that pattern in a buffer is still unverified. The frame-counter address comes from the Surface OV02C10 descriptor. The stock driver averaged about 19 frames per second. With the Surface PLL settings (below), three runs counted 46 frames over 1.53–1.56 seconds, around 30 fps. The counter stayed at zero in standby. The receiver's packet counter and a captured image still need independent validation.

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

The Surface driver lists a MIPI pixel rate of 152.8 million pixels/s for all four OV02C10 modes. The frame descriptor identifies RAW10 on virtual channel 0. At 10 bits per pixel over two lanes, this corresponds to 764 Mbit/s per lane and a 382 MHz DDR link frequency. The optional profile advertises that frequency through the endpoint and V4L2 while preserving the 160 Mpixel/s pixel-array timing used by the Linux two-lane mode. The probe checks the frequency a receiver would obtain from the sensor pad. On this laptop it returned 382 MHz and the sensor advanced 46 frames in 1.543 s. The stock comparison returned 400 MHz. These checks took place on the sensor side. [MediaTek lane-rate calculation](https://github.com/MiCode/MTK_kernel_modules/blob/fe0fa7ff68a2de0dec7ce1a04f5db6f07fd4a3b9/mtkcam/camsys/isp8/cam/mtk_cam-seninf-drv.c#L2329-L2337)

## Remaining capture work

The receiver currently describes connectivity. Its source pad has no DMA consumer. A capture driver must enable the N1X camera domain and clocks, program the CSI receiver, and deliver buffers through CAMSV. The stream-control readback does not measure frames on the wire.

On this Surface the SENI and ISP1 ACPI power methods have empty bodies. ISP1 has an IOMMU group and firmware describes CAMSV A/B/E register ranges. Linux exposes no camera generic power domain. The candidate MT6991 power-voter ranges in the Yoga port are absent from the Surface firmware resource map. Confirm their ownership and access sequence on this board before attempting live MMIO.

On this Surface, the Windows SENINF driver requests power from the camera system device. The receiver opens interface `f2f21a89-0bef-4e42-b8ad-e74e2badd446`. The installed Windows registry associates that interface with `ACPI\NVDA2801`, and the `nvCamsys` INF binds to the same ID. The receiver sends a domain ID and an on/off flag. The CAMSYS handler forwards a 256-byte message and waits for completion.

The Surface camera SSDT identifies the mailbox through ISP1 device-specific method `efbc31ec-204e-48c1-99f6-2f2afb3a2b00`. Function 1 selects resource 48, the 4 KiB window at `0x31160000`. Function 2 selects resource 60, ACPI interrupt `0x322` (802). These are indices in the combined ACPI resource list. The Windows CAMSYS INF assigns status offsets `0x100` and `0x104`. This identifies a firmware-mediated route worth testing before accessing power registers from the related phone SoC. These results came from offline inspection of the Surface SSDT, registry and driver packages (SENINF 2.12.0.0 and CAMSYS 2.22.0.0).

The CAMSYS interrupt handler finds the lowest set status bit and handles slot 31 for a reply. A successful request requires a zero reply word. The package versions 2.7, 2.22 and 2.25 all give the same status and clear offsets. Linux reports ACPI D0 for ISP1 and runtime PM as unsupported. Neither field verifies power to this mailbox.

The Surface receiver requests domain 0 and then domain 2, checking each reply. It next enables clocks 0x0a04, 0x0a09 and 0x0a0a. Firmware names the first two `cammain` and `camtg`. The third matches the SENINF gate in MediaTek’s published MT6991 clock driver. The Windows teardown releases domain 2 before domain 0. These numbers refer to the CAMSYS firmware interface. [MediaTek clock gates](https://github.com/MiCode/MTK_kernel_device_modules/blob/bsp-dali-v-oss/drivers/clk/mediatek/clk-mt6991-cam.c#L668-L709)

CAMSYS 2.22 sends the domain request in a 256-byte buffer. Byte 0 is the command type (1), bytes 1–4 hold the little-endian domain ID, and byte 5 selects on or off. CAMSYS signals request bit 0. It accepts a four-byte zero reply at mailbox offset 0xf8 after the slot-31 interrupt. The outgoing buffer overlaps that reply address, so a zero read in isolation cannot confirm a reply.

The one-shot `surface-camsys-status` module checks the two live ACPI resource indices, verifies that the platform device owns the expected 4 KiB window, and briefly claims that window. Its default invocation does only those metadata checks:

```sh
sudo insmod ./surface-camsys-status.ko
sudo rmmod surface_camsys_status
```

The separate module parameter `read_status=1` adds one 32-bit read of each status register. Accessing an unpowered bank can freeze the laptop even during a read. An idle status snapshot confirms that the registers responded at that moment. A command and completion would still be needed to establish firmware responsiveness.

After the receiver has power and CSI is configured, check whether packets arrive before bringing up CAMSV DMA. The Surface SENINF driver and MediaTek ISP8 source both check that the CSI MAC is enabled, set bit 17 at MAC offset 0xe0 and compare the low 16 bits of the packet counter at offset 0xdc. The Surface SSDT maps port 0 to the 4 KiB CSI MAC bank at 0x12a15000. No live access to that bank has been tested. A changing count would verify traffic at the receiver. Capturing the sensor’s color bars into a userspace buffer would then verify the rest of the path. [MediaTek packet counter](https://github.com/MiCode/MTK_kernel_modules/blob/fe0fa7ff68a2de0dec7ce1a04f5db6f07fd4a3b9/mtkcam/camsys/isp8/cam/mtk_csi_phy_3_0/mtk_cam-seninf-hw_phy_3_0.c#L4496-L4519)

See the [receiver power investigation](../../yoga-9n/reports/report-20261121-1432-windows-camera-power.md) for the candidate controller and its relationship to the MediaTek sources.

## CAMSV capture buffer and command format

Surface firmware describes CAMSV A at 0x3a500000. Its first SENINF output-mux entry is CAMSV 0. MediaTek’s MT6991 device tree maps the matching address to CAMSV engine 0 and camera mux 0. This identifies a candidate path for the first capture on the Surface. [MediaTek device tree](https://github.com/MiCode/MTK_kernel_device_modules/blob/bsp-dali-v-oss/arch/arm64/boot/dts/mediatek/mt6991.dts#L12573-L12596)

For the measured 1928×1092 window, packed RAW10 produces 2,410 data bytes per row. MediaTek aligns rows to 16 bytes in this mode, giving a 2,416-byte stride and 2,638,272 bytes of image payload. The vendor main-output pipeline also reserves metadata space plus 16 bytes. A capture driver must account for this when sizing the buffer. [Packed format](https://github.com/MiCode/MTK_kernel_modules/blob/fe0fa7ff68a2de0dec7ce1a04f5db6f07fd4a3b9/mtkcam/camsys/isp8/cam/mtk_cam-fmt_utils.c#L710-L722) · [Main-output allocation](https://github.com/MiCode/MTK_kernel_modules/blob/fe0fa7ff68a2de0dec7ce1a04f5db6f07fd4a3b9/mtkcam/camsys/isp8/cam/mtk_cam-sv_pipeline.c#L948-L956)

The Surface CAMSYS 2.22 driver builds command queues on the host. Each indirect register-write descriptor contains three little-endian 32-bit words. Word 0 holds the low 24 bits of the destination register address. Word 1 holds the low 32 bits of the DMA address of the values to write. Word 2 holds the next eight DMA address bits at 0–7 and the word count minus one at 16–29. The encoder splits writes exceeding 16,383 words. Both observed end-of-list paths append the words `0xc0000000, 0, 0`. The descriptor byte count includes that 12-byte end marker.

An ARM64 emulator executed the Windows serializer and both end-of-list paths against private RAM. Three synthetic writes, including a split write, yielded four descriptors plus the end marker (60 bytes). This checks the list encoding. Frame setup, submission, completion and the buffer contents still require hardware verification. [MediaTek CAMSV queue submission](https://github.com/MiCode/MTK_kernel_modules/blob/fe0fa7ff68a2de0dec7ce1a04f5db6f07fd4a3b9/mtkcam/camsys/isp8/cam/mtk_cam-sv.c#L1247-L1266)

The native Linux implementation in `surface-camsv-queue.c` builds the initial CAMSV A command list for a single packed RAW10 output on tag 0. It operates on a caller-provided 4 KiB workspace. The implementation covers the two tested RGB geometries. Live use still requires receiver power, CSI routing, DMA allocation, queue submission and completion handling.

For a repeatable comparison of the native implementation with the complete Windows queue builder, run the following with a local copy of the exact Surface CAMSYS 2.22 driver. The script builds the native composer with the system C compiler, checks the Windows driver hash and emulates its ARM64 code as an ordinary user. All queue storage is private emulator memory. The simulated image buffer addresses have no backing memory.

```sh
uv run --no-project --with unicorn==2.1.4 python replay-camsv.py /path/to/nvCamsys.sys
```

With tag 0 enabled, the composer returned a 540-byte list for a 1928×1092 frame. The test checked the 2,416-byte stride, window dimensions, packed format, output buffer address and frame sequence fields. A second job selected tag 2, a different buffer and 1920×1080 with a 2,400-byte stride. Both lists contained 44 register writes and the terminator. Disabling the tag produced an empty list for each job. For tag 0 the native code matched all 4,096 bytes of the Windows workspace at both resolutions, including the indirect values, sequence and terminator. Both runs used synthetic DMA addresses. The test also checks rejection of overlapping buffers, misalignment, address overflow and unsupported geometry. Hardware completion and image bytes are still unverified.
