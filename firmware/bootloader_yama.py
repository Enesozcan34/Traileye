"""Builds TrailEye/bootloader.bin: the arduino-esp32 3.3.13 bootloader with the XMC startup check skipped.

Why: this board's flash is XMC 0x207018 (older series). ESP-IDF >= 4.4.2 accepts only XMC C-series IDs,
treats this chip as "stuck", fails its recovery and reboots forever ("XMC flash startup fail").
The patch turns the `beqz` after is_xmc_chip_strict() in bootloader_flash_xmc_startup into a NOP,
so the function returns ESP_OK; the skipped recovery is only meant for C-series chips.
Usage: python bootloader_yama.py   (rerun only if the core version changes; offsets are checked first)
"""
import os
import shutil
import subprocess
import sys
from pathlib import Path

CORE = "3.3.13"
TOOLS = Path(os.environ["LOCALAPPDATA"]) / "Arduino15/packages/esp32/tools"
ELF = TOOLS / f"esp32s3-libs/{CORE}/bin/bootloader_qio_80m.elf"
ESPTOOL = next((TOOLS / "esptool_py").glob("*/esptool.exe"))
OFFSET = 0x3EC3                 # file offset of vaddr 0x403cbec3 (.iram_loader.text: vma 0x403cb700, file 0x3700)
BEQZ = bytes.fromhex("163a00")  # beqz a10, 403cbeca  (strict check failed -> SFDP / recovery path)
NOP = bytes.fromhex("f02000")   # nop: fall through to "movi.n a2, 0; retw.n" = return ESP_OK

here = Path(__file__).resolve().parent
work = here / "build_bootloader"
work.mkdir(exist_ok=True)
patched = work / "bootloader_qio_80m_xmcpatch.elf"
shutil.copyfile(ELF, patched)
data = bytearray(patched.read_bytes())
if data[OFFSET:OFFSET + 3] != BEQZ:
    sys.exit(f"Beklenen baytlar yok ({data[OFFSET:OFFSET + 3].hex()}): cekirdek {CORE} degil mi? Yama yapilmadi.")
data[OFFSET:OFFSET + 3] = NOP
patched.write_bytes(data)
# Same arguments the core uses for this board (platform.txt prebuild.4, FlashMode qio -> image dio 80m).
subprocess.run([str(ESPTOOL), "--chip", "esp32s3", "elf2image", "--flash-mode", "dio", "--flash-freq", "80m",
                "--flash-size", "16MB", "-o", str(here / "TrailEye" / "bootloader.bin"), str(patched)], check=True)
print("TrailEye/bootloader.bin yazildi (XMC kontrolu atlanir).")
