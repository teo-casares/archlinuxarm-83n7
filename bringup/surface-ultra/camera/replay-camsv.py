#!/usr/bin/env python3
"""Replay the Surface CAMSYS 2.22 CAMSV A command builder in private emulator RAM."""

import argparse
import ctypes
import hashlib
import struct
import subprocess
import tempfile
from pathlib import Path

from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM, UC_PROT_EXEC, UC_PROT_READ, UC_PROT_WRITE
from unicorn.arm64_const import (
    UC_ARM64_REG_PC, UC_ARM64_REG_SP, UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X30,
)


DRIVER_SHA256 = "d86c7a99a7027c1f0907414ed215eaaf14283b8bf29043fb68c42587769f3c8c"
IMAGE_BASE = 0x140000000
COMPOSE = IMAGE_BASE + 0xA8030
RETURN_PC = IMAGE_BASE + 0x1000
RAM = 0x200000
QUEUE = RAM + 0x1000
JOB = RAM + 0x2000
FRAME = RAM + 0x8000


def replay(image, native, tag, width, height, image_iova, enabled):
    emu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    pe_offset, = struct.unpack_from("<I", image, 0x3C)
    section_count, = struct.unpack_from("<H", image, pe_offset + 6)
    optional_size, = struct.unpack_from("<H", image, pe_offset + 20)
    sections = pe_offset + 24 + optional_size
    for i in range(section_count):
        size, rva, raw_size, raw_offset = struct.unpack_from("<4I", image, sections + 40 * i + 8)
        mapped = (max(size, raw_size) + 4095) & ~4095
        emu.mem_map(IMAGE_BASE + rva, mapped, UC_PROT_READ | UC_PROT_EXEC)
        emu.mem_write(IMAGE_BASE + rva, image[raw_offset:raw_offset + raw_size])
    emu.mem_map(RAM, 0x10000, UC_PROT_READ | UC_PROT_WRITE)

    def put(address, fmt, *values):
        emu.mem_write(address, struct.pack("<" + fmt, *values))

    def get(address, fmt):
        return struct.unpack("<" + fmt, emu.mem_read(address, struct.calcsize("<" + fmt)))

    stride = ((width * 10 + 7) // 8 + 15) & ~15
    sequence = 7 if width == 1928 else 0x12345678
    queue_iova = 0x5ABCD0000 if width == 1928 else 0x5FFFFF800
    put(RAM, "3Q", QUEUE, queue_iova, 4096)
    put(JOB, "Q", FRAME)
    put(FRAME + 4, "I", sequence)
    put(JOB + 0x14, "I", 3)               # CAMSV A
    tag_info = JOB + 24 * tag
    output_info = JOB + 0xC18 * tag
    put(tag_info + 0x58, "3B", enabled, enabled, enabled)
    put(tag_info + 0x5C, "B", tag)
    put(tag_info + 0x65, "B", 1)
    put(tag_info + 0x6A, "2H", width, height)
    put(output_info + 0x118, "I", 80)     # Vendor packed Bayer10 format
    put(output_info + 0x120, "H", stride)
    put(output_info + 0x130, "Q", image_iova)

    emu.reg_write(UC_ARM64_REG_X0, JOB)
    emu.reg_write(UC_ARM64_REG_X1, RAM)
    emu.reg_write(UC_ARM64_REG_X30, RETURN_PC)
    emu.reg_write(UC_ARM64_REG_SP, RAM + 0xE000)
    emu.emu_start(COMPOSE, RETURN_PC, count=100000)
    if emu.reg_read(UC_ARM64_REG_PC) != RETURN_PC or emu.reg_read(UC_ARM64_REG_X0) != 0:
        raise ValueError("CAMSV composer did not return success")

    start, size = get(RAM + 0x24, "2I")
    if not enabled:
        if size:
            raise ValueError("disabled tag generated a command list")
        print(f"tag {tag} disabled, empty command list")
        return
    if start != 0 or size != 540 or get(QUEUE + size - 12, "3I") != (0xC0000000, 0, 0):
        raise ValueError("unexpected CAMSV queue length or end marker")
    registers = {}
    for offset in range(0, size - 12, 12):
        register, low, high = get(QUEUE + offset, "3I")
        data_offset = (low | ((high & 255) << 32)) - queue_iova
        if high > 255 or data_offset % 4 or not size <= data_offset <= 4096 - 4:
            raise ValueError("invalid single-word descriptor in generated queue")
        registers[register], = get(QUEUE + data_offset, "I")

    tag_offset = 0x40 * tag
    expected = {
        0x500548 + tag_offset: width << 16, 0x50054C + tag_offset: height << 16,
        0x500554 + tag_offset: 8, 0x501210 + tag_offset: (stride << 16) | 0x10,
        0x501200 + tag_offset: image_iova & 0xFFFFFFFF, 0x501204 + tag_offset: image_iova >> 32,
    }
    for sequence_tag in range(8):
        expected[0x50057C + 0x40 * sequence_tag] = sequence
    for register, value in expected.items():
        if registers.get(register) != value:
            raise ValueError(f"unexpected value for register {register:#x}")
    if tag == 0:
        page = ctypes.create_string_buffer(4096)
        count = native(page, queue_iova, image_iova, width, height, sequence)
        if count != size or page.raw != bytes(emu.mem_read(QUEUE, 4096)):
            raise ValueError("Linux and Windows CAMSV queues differ")
        print("Linux composer matches all 4,096 workspace bytes")
    print(f"tag {tag}, {width}x{height} packed RAW10, stride {stride}, synthetic IOVA {image_iova:#x}, "
          f"{size // 12 - 1} writes and an end marker")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("driver", type=Path, help="local Surface nvCamsys.sys 2.22.0.0")
    image = parser.parse_args().driver.read_bytes()
    if hashlib.sha256(image).hexdigest() != DRIVER_SHA256:
        parser.exit(2, "The driver does not match the tested Surface CAMSYS 2.22 image.\n")
    with tempfile.TemporaryDirectory() as build:
        source = Path(__file__).with_name("surface-camsv-queue.c")
        library = Path(build) / "composer.so"
        subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-O2",
                        "-fPIC", "-shared", str(source), "-o", str(library)], check=True)
        native = ctypes.CDLL(str(library)).surface_camsv_compose_rgb
        native.argtypes = [ctypes.c_void_p, ctypes.c_uint64, ctypes.c_uint64,
                           ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32]
        native.restype = ctypes.c_int
        page = ctypes.create_string_buffer(b"X" * 4096, 4096)
        for queue_dma, image_dma, width in ((0x100001, 0x800000, 1928),
                                            (0x100000, 0x100010, 1928),
                                            (0x100000, 0xFFFFFFFFF0, 1928),
                                            (0x100000, 0x800000, 640)):
            if native(page, queue_dma, image_dma, width, 1092, 7) >= 0 or page.raw != b"X" * 4096:
                raise ValueError("invalid Linux queue input was accepted or modified the workspace")
        replay(image, native, 0, 1928, 1092, 0x3456789000, True)
        replay(image, native, 0, 1920, 1080, 0x572468A000, True)
        replay(image, native, 2, 1920, 1080, 0x572468A000, True)
        replay(image, native, 0, 1928, 1092, 0x3456789000, False)
        replay(image, native, 2, 1920, 1080, 0x572468A000, False)
