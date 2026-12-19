# BurbuMara

## English
Open firmware for Xiaomi cameras, made to work natively with [Frigate](https://frigate.video): local RTSP only, a full-resolution
main stream for recording and a small sub stream for detection, no Xiaomi cloud or P2P, and updates installed from Home Assistant.
Built on top of [Thingino](https://github.com/themactep/thingino-firmware). Not affiliated with Xiaomi.

**Status: in development. Do not install it yet.**

| Model | miot | Status |
|---|---|---|
| Mi Camera 2K (MJSXJ03HL) | `isa.camera.hlc7` | first target (microSD, no opening) |
| Mi Home Security Camera 1080p (MJSXJ02HL) | `isa.camera.hlc6` | in development: OpenIPC + the same prudynt on a translation layer ([hardware](docs/hardware-mjsxj02hl.md)); install by USB + Reset button |

- `herramientas/solo-copia/`: full flash backup from the microSD card, writing nothing to the camera. Keep that backup: it is the
  only way back to the stock firmware.
- `herramientas/instalar/`: install from the microSD card. `prepara-sd.sh` fills the card from a built image and writes the
  image's variant (SoC and sensor) next to its sha256; the installer backs up the whole flash first and writes only if the
  camera is that variant (T31N or T31L, JX-Q03P or JX-Q03).
- `docs/`: hardware notes and how-tos.

**Home Assistant.** The camera speaks the ESPHome native API (encrypted) and announces itself by mDNS: Home Assistant
discovers it and adds it with its ESPHome integration, handing it its encryption key on the way ([how](docs/esphome.md)).
It brings a *Camera* switch (standby: no video, no infrared, no microphone; it holds after a power cut), day/night,
infrared LEDs, 180° rotation, mains frequency, main codec, detection stream size, microphone, a sound level sensor, the
speaker as a media player (text-to-speech, announcements, volume, mute) plus a chime, a *Speaking* sensor while it plays,
an Assist satellite (talk to Home Assistant's voice assistant through the camera; its wake word (with an optional ding) behind a *Listen for the
wake word* switch, or an *Ask the assistant* button), restart, diagnostics (with a *microSD card* sensor), and a *Firmware*
update entity, with a *Test versions* switch to also be offered the releases marked as a test. A camera that has them also
gets the *Infrared brightness* (1-100 %) and the *Status LED*. Frigate keeps its RTSP streams, untouched.

**Updates.** The *Firmware* entity offers each new GitHub release. An update only rewrites the kernel and the system: the
bootloader and the settings are never touched. Nothing is written until the release's signature, the camera model, the
checksums and the free memory have been checked; each part is read back after writing. If writing ever failed, the camera
does not restart on its own (so it never boots a half-written system) and is recovered with the full image on the microSD card, like a first install. The
result of the last update is shown in the summary of the *Firmware* entity, in plain words and with an error code when it
failed.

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
| Mi Home Security Camera 1080p (MJSXJ02HL) | `isa.camera.hlc6` | en desarrollo: OpenIPC + el mismo prudynt sobre una capa de traducción ([hardware](docs/hardware-mjsxj02hl.md)); se instala por USB + botón Reset |

- `herramientas/solo-copia/`: copia completa de la flash desde la microSD, sin escribir nada en la cámara. Guarda esa copia: es
  la única forma de volver al firmware original.
- `herramientas/instalar/`: instalación desde la microSD. `prepara-sd.sh` rellena la tarjeta a partir de una imagen compilada y
  escribe su variante (SoC y sensor) junto a su sha256; el instalador copia antes la flash entera y solo escribe si la cámara es
  de esa variante (T31N o T31L, JX-Q03P o JX-Q03).
- `docs/`: notas de hardware y guías.

**Home Assistant.** La cámara habla el API nativo de ESPHome (cifrado) y se anuncia por mDNS: Home Assistant la descubre y
la añade con su integración de ESPHome, y de paso le entrega su clave de cifrado ([cómo](docs/esphome.md)). Trae un
interruptor *Cámara* (reposo: sin vídeo, sin infrarrojos y sin micrófono; aguanta un corte de luz), día/noche, LED
infrarrojos, giro de 180°, frecuencia de la red, códec principal, tamaño de la emisión de detección, micrófono, un sensor de
nivel de sonido, el altavoz como reproductor multimedia (texto a voz, avisos, volumen, silencio) y un timbre, un sensor
*Hablando* mientras suena, un satélite de Assist (hablar con el asistente de voz de Home Assistant a través de la cámara; su
palabra de activación, con un «ding» opcional, tras un interruptor *Escuchar la palabra de activación*, o un botón *Preguntar al asistente*),
reinicio, diagnóstico (con un sensor *Tarjeta microSD*) y una entidad de actualización *Firmware*, con un interruptor
*Versiones de prueba* para que también ofrezca las publicaciones marcadas como de prueba. Si la cámara las tiene, también
aparecen la *Intensidad del infrarrojo* (1-100 %) y el *LED de estado*. Frigate conserva sus emisiones RTSP, sin cambios.

**Actualizaciones.** La entidad *Firmware* ofrece cada publicación nueva de GitHub. Una actualización solo regraba el núcleo y
el sistema: el cargador de arranque y los ajustes no se tocan nunca. No se escribe nada hasta comprobar la firma de la
publicación, el modelo de la cámara, las sumas de control y la memoria libre; cada parte se relee después de grabarla. Si
alguna vez fallara la grabación, la cámara no se reinicia sola (para no arrancar un sistema a medio escribir) y se recupera con la imagen completa en la
microSD, como en la primera instalación. El resultado de la última actualización se ve en el
resumen de la entidad *Firmware*, explicado y con un código de error si falló.

Licencia: GPL-2.0, como Thingino.
