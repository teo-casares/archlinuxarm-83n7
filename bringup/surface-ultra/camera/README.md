# Surface Laptop Ultra RGB camera probe

This manual diagnostic powers the OV02C10, links it to the existing N1X receiver skeleton and exercises the sensor's stream control. It was tested on the Microsoft Surface Laptop Ultra with Omarchy 7.3.0-47 on arm64.

Build in this directory with the running kernel's headers installed, then run the bounded test. It uses the in-tree ov02c10 module, v4l-utils and udevadm.

```sh
make -C /lib/modules/$(uname -r)/build M="$PWD" W=1 modules
sudo ./probe
```

The test claims the privacy LED before enabling the sensor rails and MCLK gate. The sensor driver controls reset. The board's GPIO roles come from CAMF on the Surface, and the Windows front-camera INF identifies CSI port 0. The test describes two data lanes and a 400 MHz link and gives the sensor driver its expected 19.2 MHz clock rate. The physical frequencies and lane wiring still need validation.

On the test machine the kernel matched the sensor chip ID and exposed an enabled link from OV02C10 to SENINF. The source pad reported 1928×1092 10-bit Bayer. The bounded stream test programmed the mode with the stock sensor driver and read the sensor's register 0x0100 as 1 during streaming and 0 after requesting standby. The script unloads the temporary modules and restores the previous ov02c10 module state. Power GPIOs and the indicator returned low after testing.

## Remaining capture work

The receiver currently describes connectivity. Its source pad has no DMA consumer. A capture driver must enable the N1X camera domain and clocks, program the CSI receiver, and deliver buffers through CAMSV. The stream-control readback does not measure frames on the wire.

On this Surface the SENI and ISP1 ACPI power methods have empty bodies. ISP1 has an IOMMU group and firmware describes CAMSV A/B/E register ranges. Linux exposes no camera generic power domain. The candidate MT6991 power-voter ranges in the Yoga port are absent from the Surface firmware resource map. Confirm their ownership and access sequence on this board before attempting live MMIO.

See the [receiver power investigation](../../yoga-9n/reports/report-20261121-1432-windows-camera-power.md) for the candidate controller and its relationship to the MediaTek sources.
