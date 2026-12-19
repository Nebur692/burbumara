# Mi Home Security Camera 1080p (MJSXJ02HL, miot `isa.camera.hlc6`): hardware and design / hardware y diseño

## English
Taken from OpenIPC's board files for this camera ([device-mjsxj02hl](https://github.com/OpenIPC/device-mjsxj02hl)) and from
the stock firmware as unpacked by [kasitoru/mjsxj02hl_firmware](https://github.com/kasitoru/mjsxj02hl_firmware) (4.0.5_0105).
Not yet checked on a unit of ours.

| Part | Value |
|---|---|
| SoC | HiSilicon Hi3518EV300 (Hi3516EV200 family), ARM Cortex-A7 |
| Sensor | SOI JX-F22 in that stock firmware (`libsns_f22`); OpenIPC's board uses the F23 tuning. OpenIPC finds the sensor at boot |
| Flash | 16 MiB SPI NOR |
| RAM | 64 MiB: 35 MiB for Linux, the rest for the video pipeline (MMZ) |
| WiFi | Realtek RTL8189FS (SDIO) |
| Infrared cut filter | GPIO 70 and 68 |
| Infrared LEDs | GPIO 54 |
| Speaker amplifier | GPIO 55 |
| Status LEDs | orange GPIO 52, blue GPIO 53 |
| Microphone | 8 kHz in the stock firmware |

The stock firmware uses HiSilicon's own audio processing (echo cancellation, noise reduction, automatic gain, high-pass
filter: `libhive_*`), HiSilicon's day/night library (`lib_hiir_auto`) and its own image tuning for day and for infrared
(`sensor.ini`).

### How BurbuMara runs on it
The Mi 2K (Ingenic T31) and this camera run **the same streamer**, prudynt, with the same patches. prudynt speaks Ingenic's
media API (IMP). On this camera a translation layer gives it that API on top of HiSilicon's (MPI): Ingenic modelled its
API on HiSilicon's, so most parts have a direct counterpart.

| Ingenic (IMP) | HiSilicon (MPI) |
|---|---|
| System, Bind | SYS, VB, SYS_Bind |
| ISP, sensor | VI + ISP, the sensor library |
| FrameSource channel | VPSS channel |
| Encoder group and channel | VENC channel |
| AI / AO (with echo cancellation) | AI / AO (with VQE) |

So Home Assistant, Frigate and the agent see the same camera on both models: the same streams (`/ch0`, `/ch1`), OPUS audio,
two-way talk, the same settings and entities. Every fix to the streamer serves both.

The system underneath is OpenIPC (Linux 4.9, HiSilicon's drivers), built without Majestic (closed, with licences, telemetry
and cloud services).


### The translation layer today (`paquetes/burbumara-imp`)
Built and run on a test bench (`paquetes/burbumara-imp/banco`): the real prudynt on the layer, on a fake HiSilicon MPI
that checks every call (memory pools, bindings, sizes, frame rates, buffers released) and plays recorded H.264/H.265 clips
and a test tone. The bench checks both streams (codec, size, frames, no decoding errors), Opus audio, the speaker,
two-way talk the way Frigate sends it, privacy, and day/night end to end (Thingino's daynightd on the layer's exposure
reading, the filter and LED pins in order, the picture to black and white and back). On the camera itself nothing has
been checked yet.

| Part | State |
|---|---|
| Video: two streams, H.264 and H.265, rate control, GOP, frame rate, IDR | done |
| Microphone (AI) and speaker (AO), volume and mute | done |
| G.711 encode and decode | done (in software); decoding checked on the bench through two-way talk |
| Two-way talk (ONVIF backchannel, as Frigate's go2rtc sends it) | done, with patch 0107 to prudynt: its first RTSP client counted as "nobody talking", and each 20 ms packet started a new call |
| Mirror and flip, day/night picture (black and white), sensor frame rate | done. The sensor is mounted upside down on this board (`SENSOR_UPSIDE_DOWN=1`): *Rotate 180°* counts from the camera standing upright |
| Light reading for day/night | done: the exposure (time x gains) and the white balance gains written every second to `/run/burbumara/isp-m0` in the format of Ingenic's `/proc/jz/isp/isp-m0`, so Thingino's daynightd runs with the same BurbuMara patch as on the Thingino cameras (`paquetes/burbumara-placa`) |
| Brightness, contrast, saturation, hue (ISP CSC) | written, to check on the camera |
| High-pass filter and automatic gain | done, our own in prudynt (patch 0109), the same on both cameras: a 100 Hz fourth-order high-pass and a level control that lifts sound to about -25 dBFS and keeps the quiet under -56 dBFS |
| Noise reduction (VQE) | done: HiSilicon's own (the talk engine's ANR), as Xiaomi's firmware sets it, read from its `liblocalsdk.so` (`MIC_NR=hisi`) |
| Echo cancellation | not yet |
| Speaker device only while playing | done: left running empty, its DMA puts a click into the microphone every 20 ms (measured 19-12-2026); it opens with the first sound and closes 2 s after the last, as Xiaomi's firmware does |
| Burned-in text and privacy masks (OSD) | not drawn. prudynt's privacy mode still works on H.264 streams (it sends a flat grey frame it builds itself); with the main stream in H.265, as configured, prudynt refuses it and leaves the picture as it is, as on the Mi 2K |
| Motion detection (IVS) | not yet: off in this camera's settings |
| Other image tuning (exposure, white balance, sharpness, noise filters) | not yet: the sensor profile's values apply |

The sensor profile is OpenIPC's (`/etc/sensors/<sensor>*.ini`, the sensor OpenIPC detected at boot); `S95prudynt` passes
it to the layer.

The pins above are in `capa/<camera>/placa.conf`, read by `burbumara-placa`: the speaker amplifier goes on at boot, and
`burbumara-daynight` (what daynightd runs) pulses the filter coil, then switches the LEDs, never infrared light through
the filter. Their levels (which side of the coil is "day", whether the LEDs light high or low) are confirmed on the
camera by eye; `placa.conf` says what to swap.

### Settings, watchdog and updates
The same `burbumara-conf`, `burbumara-vigia` and `burbumara-ota` as on the Thingino cameras; they read
`/usr/share/burbumara/plataforma` for what differs on OpenIPC:

| | Thingino | OpenIPC |
|---|---|---|
| WiFi network and MAC | `wlan`, `thingino.json` | the bootloader environment (`wlanssid`, `wlanpass`, `wlanmac`), as OpenIPC reads it |
| Time zone and NTP | `timectl` | `/etc/TZ` (the zone's POSIX rule, from a table built with the image) and `/etc/ntp.conf` |
| Day/night | `daynight`, `light`, `/etc/thingino.json` | `burbumara-daynight`, `/etc/burbumara/daynight.json` |
| Boot order | settings S10, watchdog S33 | settings S39 (after mdev mounts the card, before the WiFi), watchdog S97 (after the video, S95) |
| Model for updates | `IMAGE_ID` in `os-release` | `/usr/share/burbumara/modelo` |

An update writes only the kernel and rootfs partitions, as on the Thingino cameras; `prepara-publicacion.sh` takes
OpenIPC's `uImage` and `rootfs.squashfs`. The test benches in `herramientas/` run every case on both.

### What the stock firmware does (read from a full flash copy, 4.5.6_0168)

Read statically from `liblocalsdk.so`, `init_app.sh` and `load3518ev300` in the camera's own app partition. Nothing
below has been run on the camera yet unless it says so.

| Part | Stock firmware | BurbuMara today |
|---|---|---|
| Infrared cut filter | GPIO 70, then 100 ms later GPIO 68, both to the **same** level and left there: 1 = filter out (night), 0 = filter in (day) | the same (`IRCUT_MODE=level`) |
| Infrared LEDs | PWM channel 3 at 1 kHz (period 1 000 000 ns); the duty is stepped by ±200, ±1000 and +10 000 ns at night so that close objects do not burn out. GPIO 54 is not in the stock GPIO table, so the pin is muxed to PWM3 | PWM3 at 1 kHz: the pad muxed to it (iocfg 0x112C006C, function 2, as Xiaomi's U-Boot sets it), the brightness from Home Assistant (*Infrared brightness*, 1-100 %); GPIO 54 is set as well |
| Status LEDs | GPIO 52 and 53, each on while its colour is wanted | *Status LED* in Home Assistant, off by default: blue while video and WiFi are up, orange when one is down |
| microSD card detect | GPIO 9, input | the kernel's own card detection (`mmcblk0`): the *microSD card* sensor |
| Microphone path | the SoC's inner codec (ACODEC), the differential input, as Xiaomi's firmware sets it (measured with a person counting aloud in front of the camera: 8 dB more voice and 4 dB less floor than input 1, which also carries a click every 40 ms) | set up when the microphone opens: the board's input and boost (`placa.conf` `MIC_INPUT`, `MIC_BOOST`), the codec's own high-pass, and prudynt's *mic_gain* in the codec's 2 dB steps (0-30 dB). Before 0.1.16 nothing set it: the reset state (input 1, 6 dB) recorded a voice in the room at about -67 dBFS |
| Reset button | GPIO 0, input | U-Boot only |
| Speaker amplifier | GPIO 55, output, 1 at boot | the same |
| Unknown | GPIO 16, output, 0 at boot | not used |
| Memory | 45 MB for Linux, **19 MB of MMZ**; the sensor runs 1080p at 20 fps | 35 MB / 29 MB, 19.3 MB of it used; 1080p at 15 fps |
| Sensor clock | not checked | 24 MHz: OpenIPC gives sensors it does not list 27 MHz, and the F22 then ran 1.125x fast (16.9 fps at 15); fixed by `parches-openipc/hisilicon-opensdk` |
| Image tuning | HiSilicon `scene_auto` (`libsceneauto.so`) with `config_product_scene_1080p20_linear.ini` (day) and `..._linear_ir.ini` (infrared): AE, AWB, CCM, gamma, sharpening, noise reduction per ISO, DRC, dehaze, LDCI | the same library and files, copied to the camera from its own flash copy (`herramientas/escena-mjsxj02hl.sh`, never in the image), with dynamic fps and bitrate off for Frigate; without them, OpenIPC's sensor profile |
| Day/night | the same `photo_sensitive_*` algorithm as on the hlc7 cameras: day to night when the exposure stays above 10 000 000 and stable (ratio 0.87 to 1.13); night to day by exposure (1 500 000 / 2 000 000) and by the colour of the scene (rgain/bgain checks around 148-155 and 185-191) | daynightd |

The exposure and white balance queries the day/night meter needs (`HI_MPI_ISP_QueryExposureInfo`,
`HI_MPI_ISP_QueryWBInfo`) live in `lib_hiae.so` and `lib_hiawb.so`, not in `libisp.so`: the translation layer looks
for them there.

The stock vendor libraries are other builds than OpenIPC's (`libsns_f22`, `libisp`, `libmpi`, `lib_hiae`, `lib_hiawb`
all differ). Divinus sets VI offline + VPSS online, which needs a pool of raw frames; BurbuMara runs VI online + VPSS
online on the main pipe (`BURBUMARA_VI_MODE=offline` goes back), with no raw pool: 19.3 MB of MMZ instead of 25.6 MB.

HiSilicon's libraries were built for uClibc, whose ctype table numbers the classes as `1 << bit` (space = 0x20)
where musl, like glibc, swaps the bytes (space = 0x2000): `libmuslshim` hands them a swapped copy, or `scene_auto`
reads every key of its files with the spaces in and finds none.

### Installing it, and going back
Without opening the camera: a USB **data** cable (the one in the box only carries power) and the Reset button. Held
while the cable goes in, the SoC's boot ROM waits for a download over USB instead of booting the flash. The ROM is mask
ROM, so this works whatever the flash holds and whatever Xiaomi firmware version the camera had. The tool is
[hisiburn](https://github.com/martepato/openipc-hi3518ev300-burner) (MIT, Linux, libusb), at a fixed commit, with the
three patches in `herramientas/hisiburn/` that make it work with this camera.

1. **Full copy first, twice.** The copy loads an "agent" U-Boot into RAM (its `tools/build-agent-uboot.sh`), which
   only reads: OpenIPC's released U-Boot writes a default environment to flash just by starting, so it is not used
   for reading. Both copies must be identical and 16 MiB. The copy holds the camera's own keys: it stays private.
2. **Install** with hisiburn's `mjsxj02hl-16m` layout: U-Boot at 0 (OpenIPC's own, at the SHA-256 in `openipc.ref`),
   environment at 0x40000, kernel at 0x50000 (3 MB), system at 0x350000 (10 MB), settings from 0xD50000 (erased).
   `compila-openipc.sh` prepares the set in `output/images/usb` with its `sha256sums.txt`, and hisiburn checks every
   file before it erases anything. Each partition is then read back from the flash and compared.
3. **The environment** (`env.bin`, built by `herramientas/env-openipc.py`) is OpenIPC's default plus the changes in
   `capa/<camera>/uboot-env`: the 16 MB layout (the default is the 8 MB one, with the system at 0x250000, where this
   camera would boot nothing), Xiaomi's memory split (35 MB for Linux) and the allocator for 64 MB boards. No secrets
   go into the flash.
4. **First boot** with the SD card holding `burbumara.conf`: WiFi network, MAC, name, time zone and RTSP account, as on
   the Thingino cameras (settings S39 run after the card is mounted and before the WiFi starts).
5. **WiFi**: the chip has no power pin; it needs its SDIO pads muxed and the controller told to look again
   (`capa/<camera>/wireless-sdio`, added to OpenIPC's `/etc/wireless/sdio`). OpenIPC's `rtl8189fs-generic` profile is
   for Ingenic boards and does nothing here.

**Going back:** the same button and cable, and hisiburn's `restore` of the first copy, with the agent U-Boot and a
read-back in the same session. It needs no network and no working firmware on the camera.

## Español
Sacado de los ficheros de OpenIPC para esta cámara ([device-mjsxj02hl](https://github.com/OpenIPC/device-mjsxj02hl)) y del
firmware original desempaquetado por [kasitoru/mjsxj02hl_firmware](https://github.com/kasitoru/mjsxj02hl_firmware) (4.0.5_0105).
Aún sin comprobar en una unidad nuestra.

| Pieza | Valor |
|---|---|
| SoC | HiSilicon Hi3518EV300 (familia Hi3516EV200), ARM Cortex-A7 |
| Sensor | SOI JX-F22 en ese firmware original (`libsns_f22`); la placa de OpenIPC usa el ajuste del F23. OpenIPC detecta el sensor al arrancar |
| Flash | 16 MiB SPI NOR |
| RAM | 64 MiB: 35 MiB para Linux y el resto para el vídeo (MMZ) |
| WiFi | Realtek RTL8189FS (SDIO) |
| Filtro de infrarrojos | GPIO 70 y 68 |
| LED infrarrojos | GPIO 54 |
| Amplificador del altavoz | GPIO 55 |
| LED de estado | naranja GPIO 52, azul GPIO 53 |
| Micrófono | 8 kHz en el firmware original |

El firmware original usa el procesado de audio de HiSilicon (cancelación de eco, reducción de ruido, ganancia automática,
filtro de graves: `libhive_*`), su librería de día y noche (`lib_hiir_auto`) y su propio ajuste de imagen para el día y para
el infrarrojo (`sensor.ini`).

### Cómo funciona BurbuMara en ella
La Mi 2K (Ingenic T31) y esta cámara llevan **el mismo programa de vídeo**, prudynt, con los mismos parches. prudynt habla la
interfaz de vídeo de Ingenic (IMP). En esta cámara, una capa de traducción le da esa interfaz sobre la de HiSilicon (MPI):
Ingenic copió el diseño de la de HiSilicon, así que casi todas las piezas tienen equivalente directo (tabla de arriba).

Así Home Assistant, Frigate y el agente ven la misma cámara en los dos modelos: las mismas emisiones (`/ch0`, `/ch1`), audio
OPUS, conversación, los mismos ajustes y entidades. Cada arreglo del programa de vídeo vale para las dos.

Por debajo va OpenIPC (Linux 4.9, los controladores de HiSilicon), sin Majestic (cerrado, con licencias, telemetría y
servicios en la nube).

### La capa de traducción hoy (`paquetes/burbumara-imp`)
Compilada y probada en un banco (`paquetes/burbumara-imp/banco`): el prudynt de verdad sobre la capa, encima de una MPI de
HiSilicon de mentira que vigila cada llamada (memoria de vídeo, enlaces, tamaños, fotogramas por segundo, búferes devueltos)
y emite clips grabados en H.264/H.265 y un tono de prueba. El banco comprueba las dos emisiones (códec, tamaño, fotogramas,
sin errores al decodificar), el audio Opus, el altavoz, la conversación tal como la manda Frigate, la privacidad y el
día/noche de punta a punta (el daynightd de Thingino sobre la lectura de exposición de la capa, los pines del filtro y del
LED en su orden, la imagen a blanco y negro y vuelta). En la cámara de verdad aún no se ha comprobado nada.

| Pieza | Estado |
|---|---|
| Vídeo: dos emisiones, H.264 y H.265, control de tasa, GOP, fotogramas por segundo, IDR | hecho |
| Micrófono (AI) y altavoz (AO), volumen y silencio | hecho |
| G.711 de ida y vuelta | hecho (por software); la decodificación, probada en el banco con la conversación |
| Conversación (canal de vuelta ONVIF, como lo manda el go2rtc de Frigate) | hecho, con el parche 0107 a prudynt: su primer cliente RTSP contaba como «nadie habla» y cada paquete de 20 ms abría una llamada nueva |
| Espejo y volteo, imagen de día/noche (blanco y negro), fotogramas del sensor | hecho. En esta placa el sensor va montado girado (`SENSOR_UPSIDE_DOWN=1`): *Girar 180°* cuenta desde la cámara derecha |
| Lectura de luz para el día/noche | hecho: la exposición (tiempo × ganancias) y las ganancias del balance de blancos se escriben cada segundo en `/run/burbumara/isp-m0` con el formato del `/proc/jz/isp/isp-m0` de Ingenic, así el daynightd de Thingino funciona con el mismo parche de BurbuMara que en las cámaras Thingino (`paquetes/burbumara-placa`) |
| Brillo, contraste, saturación, matiz (CSC del ISP) | escrito, falta comprobarlo en la cámara |
| Paso alto y ganancia automática | hecho, propios en prudynt (parche 0109), iguales en las dos cámaras: un paso alto de cuarto orden a 100 Hz y un control de nivel que sube el sonido a unos -25 dBFS y deja el silencio por debajo de -56 dBFS |
| Reducción de ruido (VQE) | hecha: la de HiSilicon (el ANR del motor de conversación), configurada como la del firmware de Xiaomi, leída de su `liblocalsdk.so` (`MIC_NR=hisi`) |
| Cancelación de eco | aún no |
| Altavoz solo mientras suena | hecho: abierto y vacío, su DMA mete un chasquido en el micro cada 20 ms (medido el 19-12-2026); se abre con el primer sonido y se cierra 2 s después del último, como en el firmware de Xiaomi |
| Texto grabado y máscaras (OSD) | no se dibujan. La privacidad de prudynt funciona igual en las emisiones H.264 (manda un fotograma gris y plano que fabrica él); con la principal en H.265, como está configurada, prudynt la rechaza y deja la imagen como está, igual que en la Mi 2K |
| Detección de movimiento (IVS) | aún no: apagada en los ajustes de esta cámara |
| El resto del ajuste de imagen (exposición, balance de blancos, nitidez, filtros de ruido) | aún no: mandan los valores del perfil del sensor |

El perfil del sensor es el de OpenIPC (`/etc/sensors/<sensor>*.ini`, el sensor que OpenIPC detecta al arrancar);
`S95prudynt` se lo pasa a la capa.

Los pines de arriba están en `capa/<cámara>/placa.conf` y los lee `burbumara-placa`: el amplificador del altavoz se
enciende al arrancar, y `burbumara-daynight` (lo que ejecuta daynightd) da el pulso a la bobina del filtro y luego cambia
los LED, nunca luz infrarroja a través del filtro. Sus niveles (qué lado de la bobina es «día», si los LED se encienden
con 1 o con 0) se confirman en la cámara a ojo; `placa.conf` dice qué cambiar.

### Ajustes, vigía y actualizaciones
Los mismos `burbumara-conf`, `burbumara-vigia` y `burbumara-ota` que en las cámaras Thingino; leen
`/usr/share/burbumara/plataforma` para lo que cambia en OpenIPC:

| | Thingino | OpenIPC |
|---|---|---|
| Red WiFi y su MAC | `wlan`, `thingino.json` | el entorno del cargador de arranque (`wlanssid`, `wlanpass`, `wlanmac`), como lo lee OpenIPC |
| Zona horaria y NTP | `timectl` | `/etc/TZ` (la regla POSIX de la zona, de una tabla que se genera con la imagen) y `/etc/ntp.conf` |
| Día/noche | `daynight`, `light`, `/etc/thingino.json` | `burbumara-daynight`, `/etc/burbumara/daynight.json` |
| Orden de arranque | ajustes S10, vigía S33 | ajustes S39 (después de que mdev monte la tarjeta y antes del WiFi), vigía S97 (después del vídeo, S95) |
| Modelo para las actualizaciones | `IMAGE_ID` en `os-release` | `/usr/share/burbumara/modelo` |

Una actualización escribe solo las particiones del núcleo y del sistema, como en las cámaras Thingino;
`prepara-publicacion.sh` toma el `uImage` y el `rootfs.squashfs` de OpenIPC. Los bancos de pruebas de
`herramientas/` pasan todos los casos en las dos.

### Lo que hace el firmware original (leído de una copia completa de la flash, 4.5.6_0168)

Leído sin ejecutar de `liblocalsdk.so`, `init_app.sh` y `load3518ev300` de la partición de aplicaciones de la propia
cámara. Nada de esto se ha probado aún en la cámara salvo que se diga.

| Pieza | Firmware original | BurbuMara hoy |
|---|---|---|
| Filtro de infrarrojos | GPIO 70 y, 100 ms después, GPIO 68, los dos al **mismo** nivel y se quedan así: 1 = filtro fuera (noche), 0 = filtro puesto (día) | igual (`IRCUT_MODE=level`) |
| LED infrarrojos | canal 3 de PWM a 1 kHz (periodo 1 000 000 ns); de noche el ciclo sube y baja en pasos de ±200, ±1000 y +10 000 ns para no quemar lo que está cerca. El GPIO 54 no está en la tabla de GPIO original: el pin trabaja como PWM3 | PWM3 a 1 kHz: el pin trabaja como PWM (iocfg 0x112C006C, función 2, como lo deja el U-Boot de Xiaomi) y la intensidad sale de Home Assistant (*Intensidad del infrarrojo*, 1-100 %); el GPIO 54 se pone también |
| LED de estado | GPIO 52 y 53, cada uno encendido mientras se quiere su color | *LED de estado* en Home Assistant, apagado de serie: azul mientras van el vídeo y la WiFi, naranja si falla uno |
| Detección de la microSD | GPIO 9, entrada | la detección de tarjeta del propio núcleo (`mmcblk0`): el sensor *Tarjeta microSD* |
| Camino del micrófono | el códec interno del SoC (ACODEC), la entrada diferencial, como la pone el firmware de Xiaomi (medido con una persona contando en voz alta delante de la cámara: 8 dB más de voz y 4 dB menos de fondo que la entrada 1, que además trae un chasquido cada 40 ms) | se configura al abrir el micro: la entrada y el refuerzo de la placa (`placa.conf` `MIC_INPUT`, `MIC_BOOST`), el paso alto del propio códec y el *mic_gain* de prudynt en los pasos de 2 dB del códec (0-30 dB). Antes de la 0.1.16 nadie lo configuraba: el estado de arranque (entrada 1, 6 dB) grababa una voz en la habitación a unos -67 dBFS |
| Botón de reinicio | GPIO 0, entrada | solo U-Boot |
| Amplificador del altavoz | GPIO 55, salida, a 1 al arrancar | igual |
| Desconocido | GPIO 16, salida, a 0 al arrancar | sin usar |
| Memoria | 45 MB para Linux y **19 MB de MMZ**; el sensor va a 1080p y 20 fps | 35 MB / 29 MB, de ellos 19,3 MB en uso; 1080p a 15 fps |
| Reloj del sensor | sin comprobar | 24 MHz: OpenIPC da 27 MHz a los sensores que no tiene en su lista, y el F22 iba 1,125 veces más rápido (16,9 fps pidiendo 15); lo arregla `parches-openipc/hisilicon-opensdk` |
| Ajuste de imagen | `scene_auto` de HiSilicon (`libsceneauto.so`) con `config_product_scene_1080p20_linear.ini` (día) y `..._linear_ir.ini` (infrarrojo): AE, AWB, CCM, gamma, nitidez, ruido por ISO, DRC, antiniebla, LDCI | la misma biblioteca y ficheros, copiados a la cámara desde su propia copia de la flash (`herramientas/escena-mjsxj02hl.sh`, nunca en la imagen), con los fps y la tasa dinámicos apagados por Frigate; sin ellos, el perfil del sensor de OpenIPC |
| Día/noche | el mismo algoritmo `photo_sensitive_*` que en las hlc7: de día a noche cuando la exposición pasa de 10 000 000 y se mantiene estable (proporción de 0,87 a 1,13); de noche a día por exposición (1 500 000 / 2 000 000) y por el color de la escena (rgain/bgain hacia 148-155 y 185-191) | daynightd |

Las consultas de exposición y balance de blancos que necesita el medidor de día/noche
(`HI_MPI_ISP_QueryExposureInfo`, `HI_MPI_ISP_QueryWBInfo`) están en `lib_hiae.so` y `lib_hiawb.so`, no en
`libisp.so`: la capa de traducción las busca ahí.

Las bibliotecas del fabricante del firmware original son otra compilación que las de OpenIPC (`libsns_f22`, `libisp`,
`libmpi`, `lib_hiae` y `lib_hiawb` difieren). Divinus pone VI offline + VPSS online, que necesita una cola de
imágenes en bruto; BurbuMara va con VI online + VPSS online en la tubería principal (`BURBUMARA_VI_MODE=offline` vuelve
atrás) y sin esa cola: 19,3 MB de MMZ en vez de 25,6 MB.

Las bibliotecas de HiSilicon se compilaron para uClibc, cuya tabla ctype numera las clases como `1 << bit` (espacio =
0x20) cuando musl, como glibc, cambia los bytes de orden (espacio = 0x2000): `libmuslshim` les da una copia con los
bytes cambiados, o `scene_auto` lee todas las claves de sus ficheros con los espacios dentro y no encuentra ninguna.

### Instalarla, y la vuelta atrás
Sin abrir la cámara: un cable USB **de datos** (el de la caja solo lleva corriente) y el botón Reset. Pulsado mientras
se enchufa el cable, la ROM de arranque del chip espera una descarga por USB en vez de arrancar la flash. Es ROM de
máscara, así que funciona tenga lo que tenga la flash y sea cual sea la versión de Xiaomi que llevaba la cámara. La
herramienta es [hisiburn](https://github.com/martepato/openipc-hi3518ev300-burner) (MIT, Linux, libusb), en un commit fijo, con los
tres parches de `herramientas/hisiburn/` que lo hacen funcionar con esta cámara.

1. **Primero, la copia completa, dos veces.** La copia carga en RAM un U-Boot «agente» (su `tools/build-agent-uboot.sh`)
   que solo lee: el U-Boot publicado por OpenIPC escribe un entorno por defecto en la flash solo con arrancar, así que
   no se usa para leer. Las dos copias tienen que ser idénticas y de 16 MiB. La copia lleva las claves de la propia
   cámara: es privada.
2. **Instalación** con la tabla `mjsxj02hl-16m` de hisiburn: U-Boot en 0 (el propio de OpenIPC, con la SHA-256 de
   `openipc.ref`), entorno en 0x40000, núcleo en 0x50000 (3 MB), sistema en 0x350000 (10 MB) y ajustes desde 0xD50000
   (borrados). `compila-openipc.sh` deja el juego en `output/images/usb` con su `sha256sums.txt`, y hisiburn comprueba
   cada fichero antes de borrar nada. Después se relee de la flash cada partición y se compara.
3. **El entorno** (`env.bin`, que genera `herramientas/env-openipc.py`) es el de OpenIPC por defecto más los cambios de
   `capa/<cámara>/uboot-env`: la tabla de 16 MB (la de por defecto es la de 8 MB, con el sistema en 0x250000, donde esta
   cámara no arrancaría nada), el reparto de memoria de Xiaomi (35 MB para Linux) y el gestor de memoria de las placas
   de 64 MB. En la flash no va ningún secreto.
4. **Primer arranque** con la microSD que lleva `burbumara.conf`: red WiFi, MAC, nombre, zona horaria y cuenta RTSP,
   como en las cámaras Thingino (los ajustes S39 corren después de montar la tarjeta y antes de arrancar el WiFi).
5. **WiFi**: el chip no tiene pin de encendido; hay que poner sus patas SDIO en su función y pedir al controlador que
   vuelva a buscarlo (`capa/<cámara>/wireless-sdio`, que se añade al `/etc/wireless/sdio` de OpenIPC). El perfil
   `rtl8189fs-generic` de OpenIPC es para placas Ingenic y aquí no hace nada.

**Vuelta atrás:** el mismo botón y el mismo cable, y el `restore` de hisiburn con la primera copia, con el U-Boot agente
y releyendo en la misma sesión. No necesita red ni que la cámara arranque.
