# BurbuMara

## English
Open firmware for Xiaomi cameras, made to work natively with [Frigate](https://frigate.video): local RTSP only, a full-resolution
main stream for recording and a small sub stream for detection, no Xiaomi cloud or P2P, and updates installed from Home Assistant.
Built on top of [Thingino](https://github.com/themactep/thingino-firmware). Not affiliated with Xiaomi.

**Status: in development. Do not install it yet.**

| Model | miot | Status |
|---|---|---|
| Mi Camera 2K (MJSXJ03HL) | `isa.camera.hlc7` | first target (microSD, no opening) |
| Mi Home Security Camera 1080p (MJSXJ02HL) | `isa.camera.hlc6` | planned (USB + Reset button) |

- `herramientas/solo-copia/`: full flash backup from the microSD card, writing nothing to the camera. Keep that backup: it is the
  only way back to the stock firmware.
- `docs/`: hardware notes and how-tos.

Licence: GPL-2.0, like Thingino.

## Español
Firmware abierto para cámaras Xiaomi, hecho para funcionar de forma nativa con [Frigate](https://frigate.video): solo RTSP local,
una emisión principal a resolución completa para grabar y otra pequeña para detectar, sin la nube de Xiaomi ni P2P, y
actualizaciones que se instalan desde Home Assistant. Construido sobre [Thingino](https://github.com/themactep/thingino-firmware).
Sin relación con Xiaomi.

**Estado: en desarrollo. Todavía no lo instales.**

| Modelo | miot | Estado |
|---|---|---|
| Mi Camera 2K (MJSXJ03HL) | `isa.camera.hlc7` | primer objetivo (microSD, sin abrir) |
| Mi Home Security Camera 1080p (MJSXJ02HL) | `isa.camera.hlc6` | previsto (USB + botón Reset) |

- `herramientas/solo-copia/`: copia completa de la flash desde la microSD, sin escribir nada en la cámara. Guarda esa copia: es
  la única forma de volver al firmware original.
- `docs/`: notas de hardware y guías.

Licencia: GPL-2.0, como Thingino.
