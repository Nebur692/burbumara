# Mi Camera 2K (MJSXJ03HL, miot `isa.camera.hlc7`): hardware and stock firmware / hardware y firmware original

## English
Read from a full flash backup of a unit with stock firmware 4.6.0_0288 (variant T31N + JX-Q03P).

| Part | Value |
|---|---|
| SoC | Ingenic T31N (T31L / T31ZL units exist) |
| Sensor | JX-Q03P, 2304×1296 (a JX-Q03 variant exists) |
| Flash | 16 MiB SPI NOR, erase block 32 KiB |
| Bootloader | U-Boot 2013.07 |
| Kernel | Linux 3.10.14, `mem=42M`, `rmem=22M` reserved for the video pipeline |

Stock flash layout (`mtdparts=jz_sfc:`), offsets in hex:

| Partition | Offset | Size | Content |
|---|---|---|---|
| boot | 0x000000 | 256K | U-Boot + environment |
| kernel | 0x040000 | 1984K | uImage |
| rootfs | 0x230000 | 3904K | squashfs |
| app | 0x600000 | 3904K | squashfs (Xiaomi apps) |
| kback | 0x9D0000 | 1984K | backup bank |
| aback | 0xBC0000 | 3904K | backup bank (squashfs) |
| cfg | 0xF90000 | 384K | device config: **WiFi, keys, ids — private** |
| para | 0xFF0000 | 64K | parameters |

Boot: `bootcmd=…;sdstart;sdupdate;sf probe;sf read 0x80600000 0x40000 0x1F0000; bootm 0x80600000`. Before booting, U-Boot
looks at the microSD card for a few fixed file names; one of them is the factory test kernel `factory_t31_ZMC6tiIDQN`, which is
what the community installer uses (see `solo-copia-mi2k.md`).

A full backup contains `cfg`: it identifies the camera and holds its cloud keys. **Never publish it.**

## Español
Leído de una copia completa de la flash de una unidad con el firmware original 4.6.0_0288 (variante T31N + JX-Q03P).
Las tablas de arriba valen igual: SoC Ingenic T31N (también hay unidades T31L / T31ZL), sensor JX-Q03P 2304×1296 (hay variante
JX-Q03), flash SPI NOR de 16 MiB con bloque de 32 KiB, U-Boot 2013.07 y Linux 3.10.14.

Antes de arrancar, U-Boot mira en la microSD unos pocos nombres fijos; uno es el kernel de pruebas de fábrica
`factory_t31_ZMC6tiIDQN`, que es el que usa el instalador de la comunidad (ver `solo-copia-mi2k.md`).

Una copia completa lleva `cfg`: identifica la cámara y guarda sus claves de la nube. **No se publica nunca.**
