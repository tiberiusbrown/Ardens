"""Build the four application-only Intel HEX files with avr-gcc and avr-objcopy."""

from pathlib import Path
import subprocess


def main():
    source = Path(__file__).resolve().parent
    output = source.parents[1] / "build" / "interrupt-timing"
    output.mkdir(parents=True, exist_ok=True)

    for probe, name in enumerate(("latency", "enable", "phase", "priority"), 1):
        stem = f"interrupt_{name}"
        elf = output / f"{stem}.elf"
        subprocess.run([
            "avr-gcc", "-mmcu=atmega32u4", "-DF_CPU=16000000UL", f"-DPROBE={probe}",
            "-Os", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-ffunction-sections",
            "-fdata-sections", "-Wl,--gc-sections", source / "fixture.c", source / "probes.S",
            "-o", elf,
        ], check=True)
        subprocess.run([
            "avr-objcopy", "--output-target=ihex", "-R", ".eeprom", elf, source / f"{stem}.hex",
        ], check=True)


if __name__ == "__main__":
    main()
