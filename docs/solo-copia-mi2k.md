# «Solo copia» de una Mi Camera 2K (MJSXJ03HL) / Backup only

## English
Reads the whole 16 MB flash to the microSD card and writes nothing to the camera.
1. microSD formatted **FAT32 with an MBR (MS-DOS) table** (GPT does not work), at least 64 MB free.
2. Copy to the root of the card, and nothing else:
   - `factory_t31_ZMC6tiIDQN` (Andrik45719/MJSXJ03HL, sha256 `77ee458d01e75a3d9134bf9ef39c79126085e40b49d6b9fc03191530213f4fb8`)
   - `exec.sh` (`herramientas/solo-copia/exec.sh`, sha256 `4232fb14a7245ade07ddfd5564adf5e6d7e42b37c10efcbbb68ff4e9d43ddbb5`)
3. Camera unplugged → insert the card → plug it in. The LED blinks red/blue/pink for a few minutes; it reboots by itself into the Xiaomi firmware.
4. Unplug, take the card out. On it, in `BMARA/`: `RESULT.TXT` (`RESULTADO: OK`), the copy `COPIA.BIN` with its hash in `COPIA.SHA`, `FLASHER.TXT`, `MTD.TXT` and `SENSOR.TXT`. The flasher is gone from the card (deleted so it does not run again).
5. If the card is unchanged after 5 minutes, this firmware version no longer runs the factory file: the camera booted normally and nothing happened.

Why exec.sh: the flasher's own `init` runs `/sdcard/exec.sh`, then dumps and then calls `flashcp` with the Thingino image, on every boot. Our exec.sh dumps twice, compares, disarms the flasher and reboots before `flashcp`.

## Español
Lee la flash entera (16 MB) a la microSD y no escribe nada en la cámara.
1. microSD formateada en **FAT32 con tabla MBR (MS-DOS)** (con GPT no funciona), con al menos 64 MB libres.
2. Copiar en la raíz de la tarjeta, y nada más:
   - `factory_t31_ZMC6tiIDQN` (Andrik45719/MJSXJ03HL, sha256 `77ee458d01e75a3d9134bf9ef39c79126085e40b49d6b9fc03191530213f4fb8`)
   - `exec.sh` (`herramientas/solo-copia/exec.sh`, sha256 `4232fb14a7245ade07ddfd5564adf5e6d7e42b37c10efcbbb68ff4e9d43ddbb5`)
3. Cámara desenchufada → meter la tarjeta → enchufarla. El LED parpadea rojo/azul/rosa unos minutos; se reinicia sola con el firmware de Xiaomi.
4. Desenchufar y sacar la tarjeta. En ella, en `BMARA/`: `RESULT.TXT` (`RESULTADO: OK`), la copia `COPIA.BIN` con su huella en `COPIA.SHA`, `FLASHER.TXT`, `MTD.TXT` y `SENSOR.TXT`. El flasheador ya no está en la tarjeta (se borra para que no vuelva a correr).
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

## Correction after the install tests (11-12-2026) / Corrección tras las pruebas de instalación (11-12-2026)
- **EN:** the cause of the 10-12 loop written above was wrong. Probing the real flasher showed it mounts the card (FAT32 too) with its
  own exfat driver, which takes a new name that starts with an existing one for that same file: renaming `factory_t31_ZMC6tiIDQN` to
  `….hecho` did nothing (and said nothing), and `x.bin.sha256` overwrote `x.bin`. It also has about 25 MB of free memory, and the
  cache of a 16 MB card read is not given back by itself. So now the flasher is deleted, every name is short with none starting
  with another, and the cache is dropped after each big read. Both benches use a `mv` as strict as the real one and check the names.
- **ES:** la causa del bucle del 10-12 escrita arriba era errónea. Al sondear el flasheador real se vio que monta la tarjeta (también
  FAT32) con su propio driver exfat, que toma un nombre nuevo que empieza por uno existente como ese mismo fichero: renombrar
  `factory_t31_ZMC6tiIDQN` a `….hecho` no hacía nada (y no avisaba), y `x.bin.sha256` escribía encima de `x.bin`. Además tiene unos
  25 MB libres y la caché de una lectura de 16 MB de la tarjeta no se devuelve sola. Por eso ahora el flasheador se borra, todos los
  nombres son cortos y ninguno empieza por otro, y la caché se vacía tras cada lectura grande. Los dos bancos usan un `mv` tan
  estricto como el real y comprueban los nombres.
