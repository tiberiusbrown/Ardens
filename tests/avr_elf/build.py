"""Build the linked AVR test fixtures with avr-g++ 14.1.0 and avr-strip."""
from pathlib import Path
import subprocess


def main():
    root = Path(__file__).resolve().parents[2]
    path = Path("tests/avr_elf")
    source = path / "fixture.cpp"
    for name, debug in (("default", "-g"), ("dwarf2", "-gdwarf-2"), ("dwarf4", "-gdwarf-4")):
        subprocess.run(
            ["avr-g++", "-mmcu=atmega32u4", "-Os", debug, "-fdebug-prefix-map=" + str(root) + "=.",
             source.as_posix(), "-o", (path / f"{name}.elf").as_posix()],
            cwd=root, check=True,
        )
    subprocess.run(
        ["avr-strip", "-o", (path / "stripped.elf").as_posix(), (path / "default.elf").as_posix()],
        cwd=root, check=True,
    )


if __name__ == "__main__":
    main()
