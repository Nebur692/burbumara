# «Solo copia» de una Mi Camera 2K (MJSXJ03HL) / Backup only

## English
Reads the whole 16 MB flash to the microSD card and writes nothing to the camera.
1. microSD formatted **FAT32 with an MBR (MS-DOS) table** (GPT does not work), at least 64 MB free.
2. Copy to the root of the card, and nothing else:
   - `factory_t31_ZMC6tiIDQN` (Andrik45719/MJSXJ03HL, sha256 `77ee458d01e75a3d9134bf9ef39c79126085e40b49d6b9fc03191530213f4fb8`)
   - `exec.sh` (`herramientas/solo-copia/exec.sh`, sha256 `ab3c8e41388eddf2e9e4bb66d2821d904e9a273d44c9799f23c19db94afaf281`)
3. Camera unplugged → insert the card → plug it in. The LED blinks red/blue/pink for a few minutes; it reboots by itself into the Xiaomi firmware.
4. Unplug, take the card out. On it: `burbumara/resultado.txt` (`RESULTADO: OK`), the copy `xiaomi_mjsxj03hl_<soc>_<sensor>.bin` with its `.sha256`, `flasher.log`, `mtd.txt`, `sensor.txt`, and `factory_t31_ZMC6tiIDQN.hecho`.
5. If the card is unchanged after 5 minutes, this firmware version no longer runs the factory file: the camera booted normally and nothing happened.

Why exec.sh: the flasher's own `init` runs `/sdcard/exec.sh`, then dumps and then calls `flashcp` with the Thingino image, on every boot. Our exec.sh dumps twice, compares, disarms the flasher and reboots before `flashcp`.

## Español
Lee la flash entera (16 MB) a la microSD y no escribe nada en la cámara.
1. microSD formateada en **FAT32 con tabla MBR (MS-DOS)** (con GPT no funciona), con al menos 64 MB libres.
2. Copiar en la raíz de la tarjeta, y nada más:
   - `factory_t31_ZMC6tiIDQN` (Andrik45719/MJSXJ03HL, sha256 `77ee458d01e75a3d9134bf9ef39c79126085e40b49d6b9fc03191530213f4fb8`)
   - `exec.sh` (`herramientas/solo-copia/exec.sh`, sha256 `ab3c8e41388eddf2e9e4bb66d2821d904e9a273d44c9799f23c19db94afaf281`)
3. Cámara desenchufada → meter la tarjeta → enchufarla. El LED parpadea rojo/azul/rosa unos minutos; se reinicia sola con el firmware de Xiaomi.
4. Desenchufar y sacar la tarjeta. En ella: `burbumara/resultado.txt` (`RESULTADO: OK`), la copia `xiaomi_mjsxj03hl_<soc>_<sensor>.bin` con su `.sha256`, `flasher.log`, `mtd.txt`, `sensor.txt` y `factory_t31_ZMC6tiIDQN.hecho`.
5. Si a los 5 minutos la tarjeta sigue igual, esta versión del firmware ya no ejecuta el fichero de fábrica: la cámara arrancó normal y no pasó nada.

Por qué exec.sh: el `init` del propio flasheador ejecuta `/sdcard/exec.sh`, luego copia y luego llama a `flashcp` con la imagen de Thingino, en cada arranque. Nuestro exec.sh copia dos veces, compara, desarma el flasheador y reinicia antes de `flashcp`.

If the LED keeps cycling for more than 10 minutes, the camera is looping: unplug it and take the card out (nothing is written either way).
Si el LED sigue dando vueltas más de 10 minutos, la cámara está en bucle: desenchufarla y sacar la tarjeta (en ningún caso se escribe nada).

## Notes from the first real run / Notas de la primera prueba real
- **EN:** the flasher's busybox is minimal (`applets-flasher.txt`): no `wc`, no `basename`. And the card cannot be unmounted while
  the shell reads the script from it, so the disarm rename was lost and the camera looped. Hence: the script copies itself to RAM and
  runs from there, uses only those applets, and remounts the card read-only if it cannot unmount it. `banco.sh` tests it in a
  busybox container whose PATH only has those applets.
- **ES:** el busybox del flasheador es mínimo (`applets-flasher.txt`): ni `wc` ni `basename`. Y la tarjeta no se puede desmontar
  mientras la shell lee el guion desde ella, así que el cambio de nombre que desarma se perdía y la cámara entraba en bucle. Por eso:
  el guion se copia a la RAM y corre desde allí, solo usa esas órdenes y remonta la tarjeta en solo lectura si no puede desmontarla.
  `banco.sh` lo prueba en un contenedor de busybox con el PATH limitado a esas órdenes.
