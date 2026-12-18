# hisiburn patches / parches de hisiburn

## English
What makes [hisiburn](https://github.com/martepato/openipc-hi3518ev300-burner) work with the MJSXJ02HL over USB (install
and going back, `docs/hardware-mjsxj02hl.md`). They apply, in order, to its commit
`0616a1e01e4166bd053666661958d3f3f6abce6c`: `git apply 000*.patch`.

- `0001`: a camera that only now appeared on USB was powered off a moment ago, so what answers is the boot ROM, whose
  download window is about three seconds. hisiburn used it up asking for the burn agent's banner; it now sends the agent
  at once.
- `0002`: on a U-Boot started over USB nothing has probed the SPI flash, and a bare `getinfo spi` faults the agent
  (a NULL pointer in `hifmc100_spi_nor_probe`): `sf probe` first, once per session.
- `0003`: on Linux the kernel has already configured the device; libusb turns `set_configuration()` on it into a
  "lightweight reset" that the burn agent does not survive. Only a device not configured yet is configured.

## Español
Lo que hace funcionar [hisiburn](https://github.com/martepato/openipc-hi3518ev300-burner) con la MJSXJ02HL por USB (la
instalación y la vuelta atrás, `docs/hardware-mjsxj02hl.md`). Se aplican, en orden, sobre su commit
`0616a1e01e4166bd053666661958d3f3f6abce6c`: `git apply 000*.patch`.

- `0001`: una cámara que acaba de aparecer en el USB estaba apagada hace un momento, así que quien contesta es la ROM de
  arranque, cuya ventana de descarga dura unos tres segundos. hisiburn la gastaba pidiendo el saludo del agente de
  grabación; ahora le manda el agente enseguida.
- `0002`: en un U-Boot arrancado por USB nadie ha sondeado la flash SPI, y un `getinfo spi` a secas hace caer al agente
  (un puntero nulo en `hifmc100_spi_nor_probe`): primero `sf probe`, una vez por sesión.
- `0003`: en Linux el núcleo ya ha configurado el dispositivo; libusb convierte `set_configuration()` sobre él en un
  «reinicio ligero» al que el agente de grabación no sobrevive. Solo se configura un dispositivo que aún no lo está.
