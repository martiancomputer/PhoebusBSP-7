#!/usr/bin/env python3
"""Reject a diagnostic uImage unless both allocation and page-owner tracing start at boot."""
import argparse
import gzip
import importlib.util
import lzma
from pathlib import Path

BOOT_ARGS = b"sysctl.vm.mem_profiling=1 page_owner=on"
REQUIRED = (
    "MEM_ALLOC_PROFILING", "MEM_ALLOC_PROFILING_ENABLED_BY_DEFAULT",
    "PAGE_OWNER", "PAGE_EXTENSION", "STACKTRACE", "STACKDEPOT",
    "DEBUG_FS", "DEBUG_FS_ALLOW_ALL", "IKCONFIG", "IKCONFIG_PROC",
    "CMDLINE_BOOL", "MIPS_CMDLINE_FROM_BOOTLOADER",
)
FORBIDDEN = ("CMDLINE_OVERRIDE", "MIPS_CMDLINE_FROM_DTB",
             "MIPS_CMDLINE_DTB_EXTEND", "MIPS_CMDLINE_BUILTIN_EXTEND",
             "DEBUG_KMEMLEAK_AUTO_SCAN", "SLUB_DEBUG_ON")


def verify_payload(kernel):
    start = kernel.find(b"IKCFG_ST\x1f\x8b")
    if start < 0:
        raise ValueError("no embedded kernel configuration")
    end = kernel.index(b"IKCFG_ED", start)
    config = gzip.decompress(kernel[start + 8:end]).decode("ascii")
    entries = dict(line.split("=", 1) for line in config.splitlines()
                   if line.startswith("CONFIG_") and "=" in line)
    for symbol in REQUIRED:
        if entries.get("CONFIG_" + symbol) != "y":
            raise ValueError(f"missing CONFIG_{symbol}=y")
    for symbol in FORBIDDEN:
        if entries.get("CONFIG_" + symbol, "n") != "n":
            raise ValueError(f"unexpected CONFIG_{symbol}")
    if entries.get("CONFIG_CMDLINE") != '"' + BOOT_ARGS.decode() + '"':
        raise ValueError("unexpected built-in command line")
    # Check the actual raw kernel, independently of the compressed IKCONFIG.
    for marker in (BOOT_ARGS, b"sysctl.vm.mem_profiling", b"page_owner",
                   b"page_owner_stacks", b"show_stacks", b"allocinfo"):
        if marker + b"\0" not in kernel:
            raise ValueError(f"missing linked marker {marker!r}")


def verify_image(path):
    # Reuse the normal BSP validation for header, architecture and payload CRC.
    spec = importlib.util.spec_from_file_location(
        "kernel_image", Path(__file__).with_name("check-kernel-image.py"))
    image = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(image)
    with path.open("rb") as f:
        header = f.read(64)
        release = header[32:64].split(b"\0", 1)[0].decode("ascii")
        if not release.startswith("Linux-"):
            raise ValueError("expected a Linux uImage")
        image.verify(path, release[6:])
        decoder = gzip.GzipFile(fileobj=f) if header[31] == 1 else lzma.LZMAFile(f)
        with decoder:
            kernel = decoder.read(64 * 1024 * 1024)
            if decoder.read(1):
                raise ValueError("kernel exceeds diagnostic size bound")
    verify_payload(kernel)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("image", type=Path)
    try:
        verify_image(cli.parse_args().image)
    except (ValueError, OSError, EOFError, lzma.LZMAError) as exc:
        raise SystemExit(f"FAIL memory profile: {exc}") from exc
    print("PASS embedded IKCONFIG, allocation tags, page-owner stacks and appended boot arguments")
