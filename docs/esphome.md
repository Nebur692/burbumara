# BurbuMara in Home Assistant through the ESPHome native API / BurbuMara en Home Assistant por el API nativo de ESPHome

## English

**Decision (18-12-2026).** The camera talks to Home Assistant through the ESPHome native API, the way an ESPHome device does,
and MQTT goes away. One firmware, no choice between the two. The video for Frigate does not change: RTSP, as before.

ESPHome itself (the YAML compiler) cannot build these cameras: it targets microcontrollers, and the cameras are Linux systems
on MIPS/ARM with their own video encoder. What changes is the *link* to Home Assistant: `burbumara-agente` speaks the same
protocol an ESPHome device speaks, so Home Assistant adds the camera with its ESPHome integration.

### What Home Assistant gets

| Today (MQTT) | ESPHome API |
|---|---|
| switches, selects, numbers, the root password box | the same, same names (so the same entity ids) |
| diagnostic sensors, *Speaking*, *microSD card* | the same |
| *Firmware* update entity | the same (an ESPHome `update` entity; the updater is ours, unchanged) |
| *Play (URL)* text box, *Chime*, *Stop sound* | a **media player**: text-to-speech, announcements, media browser, volume, mute, stop; *Chime* stays as a button |
| sound level only | an **Assist satellite**: talk to Home Assistant's voice assistant through the camera and hear the answer on its speaker; announcements that ask a question (*start a conversation*); timers |

Wake word: detected by Home Assistant (openWakeWord), on the audio the camera streams while it listens. The cameras' CPUs
already carry the video. Listening for it is a switch, *Listen for the wake word*, off by default: it streams the
microphone to Home Assistant all the time. Without it, the camera listens when asked: the *Ask the assistant* button, or
an announcement that asks something (`assist_satellite.start_conversation`). A second switch, *Wake sound*, also off
by default, plays a short ding when the wake word is heard, to know when to speak; while it plays Home Assistant gets
silence, so the ding is not taken for the start of the request. *Pause after the wake word* (0-2000 ms, 0 by
default) sends silence for that long after the wake word, so its tail or a breath does not open the speech detection,
which would then close while the person waits to speak; Home Assistant then waits up to 15 s for the request.

### How it is built

`burbumara-agente`, a single resident process in C, keeps everything it does today (settings through `burbumara-conf`,
diagnostics, updates, the speaker through prudynt) and gets a new transport, in separate source files:

- `pb.c`: protobuf wire format (varint, fixed32, length-delimited), only what the messages need.
- `noise.c`: Noise_NNpsk0_25519_ChaChaPoly_SHA256, the API's encryption, on mbedtls (already in both images, for the
  update signatures: X25519, ChaCha20-Poly1305, SHA-256).
- `esphome.c`: the API server on TCP 6053: framing (plaintext and Noise), the messages of `api.proto` the camera uses,
  several clients at once, keepalive.
- `mdns.c`: an mDNS responder for `_esphomelib._tcp`, so Home Assistant discovers the camera and follows its address.
- `voz.c`: the voice assistant: the microphone, after BurbuMara's own audio chain in prudynt, comes to the agent as 16 kHz
  PCM through prudynt's own audio tap (a FIFO it writes only while someone reads it); the agent streams it to Home
  Assistant while a pipeline runs and plays the answer. prudynt patch 0110 lets the player pipe take Home Assistant's
  long URLs (it cut every command at 512 bytes).

The agent never blocks on the network: the update check (curl) runs as a child process read in the same loop, so a voice
stream is never held up.

**Encryption key.** The camera starts with none and says so (`api_encryption_provisionable`): when it is added, Home
Assistant generates a key and gives it to the camera, which keeps it in `burbumara.conf` and from then on only takes
encrypted connections. Nobody copies or sees the key. Resetting it is a setting (`burbumara-conf`), for a camera that is
moved to another Home Assistant.

**Compatibility.** The contract is ESPHome's `api.proto`. The bench connects with **aioesphomeapi**, the library Home
Assistant itself uses, so every message is checked by the real decoder; a full run also adds the camera to a real Home
Assistant in a container (discovery, key provisioning, entity ids, the media player and the satellite).

### Migration

1. Home Assistant session notified first: the MQTT entities of both cameras are removed when the new firmware goes in.
2. The only entity used by automations today is `switch.burbumara_ventana_camara` (*Buenas noches* / *Buenos días*
   scripts): the ESPHome device keeps the device name and the entity name, so the id stays the same.
3. The MQTT settings (`MQTT_*`) in `burbumara.conf` are left alone and ignored.

## Español

**Decisión (18-12-2026).** La cámara habla con Home Assistant por el API nativo de ESPHome, como lo hace un dispositivo
ESPHome, y MQTT desaparece. Un solo firmware, sin elegir entre los dos. El vídeo para Frigate no cambia: RTSP, como antes.

ESPHome en sí (el compilador de YAML) no puede compilar estas cámaras: está hecho para microcontroladores, y las cámaras son
sistemas Linux sobre MIPS/ARM con su propio codificador de vídeo. Lo que cambia es el *enlace* con Home Assistant:
`burbumara-agente` habla el mismo protocolo que un dispositivo ESPHome, así que Home Assistant añade la cámara con su
integración de ESPHome.

### Lo que recibe Home Assistant

| Hoy (MQTT) | API de ESPHome |
|---|---|
| interruptores, selectores, números, la casilla de la contraseña de root | lo mismo, con los mismos nombres (así que los mismos entity id) |
| sensores de diagnóstico, *Hablando*, *Tarjeta microSD* | lo mismo |
| entidad de actualización *Firmware* | lo mismo (una entidad `update` de ESPHome; el actualizador es el nuestro, sin cambios) |
| casilla *Reproducir (URL)*, *Timbre*, *Parar sonido* | un **reproductor multimedia**: texto a voz, avisos, explorador multimedia, volumen, silencio, parar; *Timbre* sigue como botón |
| solo el nivel de sonido | un **satélite de Assist**: hablar con el asistente de voz de Home Assistant a través de la cámara y oír la respuesta por su altavoz; avisos que hacen una pregunta (*iniciar una conversación*); temporizadores |

Palabra de activación: la detecta Home Assistant (openWakeWord), sobre el audio que la cámara le manda mientras escucha. Los
procesadores de las cámaras ya van cargados con el vídeo. Escucharla es un interruptor, *Escuchar la palabra de activación*,
apagado por defecto: manda el micrófono a Home Assistant todo el rato. Sin él, la cámara escucha cuando se le pide: el botón
*Preguntar al asistente*, o un aviso que pregunta algo (`assist_satellite.start_conversation`). Un segundo interruptor,
*Sonido de activación*, también apagado por defecto, toca un «ding» corto al oírse la palabra, para saber cuándo hablar;
mientras suena, Home Assistant recibe silencio, así que el ding no se toma por el principio de la orden. *Pausa tras la
palabra de activación* (0-2000 ms, 0 por defecto) manda silencio ese tiempo después de la palabra, para que su final o una
respiración no abran la detección de voz, que luego se cerraría mientras la persona espera para hablar; después, Home
Assistant espera la orden hasta 15 s.

### Cómo se construye

`burbumara-agente`, un único proceso residente en C, conserva todo lo que hace hoy (los ajustes por `burbumara-conf`, el
diagnóstico, las actualizaciones, el altavoz por prudynt) y recibe un transporte nuevo, en ficheros aparte:

- `pb.c`: el formato de protobuf (varint, fixed32, con longitud), solo lo que piden los mensajes.
- `noise.c`: Noise_NNpsk0_25519_ChaChaPoly_SHA256, el cifrado del API, sobre mbedtls (ya está en las dos imágenes, por las
  firmas de las actualizaciones: X25519, ChaCha20-Poly1305, SHA-256).
- `esphome.c`: el servidor del API en TCP 6053: tramas (en claro y Noise), los mensajes de `api.proto` que usa la cámara,
  varios clientes a la vez, keepalive.
- `mdns.c`: un respondedor mDNS de `_esphomelib._tcp`, para que Home Assistant descubra la cámara y siga su dirección.
- `voz.c`: el asistente de voz: el micrófono, después de la cadena de audio propia de BurbuMara en prudynt, llega al agente
  como PCM de 16 kHz por la toma de audio que ya trae prudynt (una FIFO en la que solo escribe mientras alguien la lee); el
  agente se lo manda a Home Assistant mientras corre una consulta y reproduce la respuesta. El parche 0110 de prudynt deja
  que la tubería del reproductor acepte las URL largas de Home Assistant (cortaba cada orden a los 512 bytes).

El agente nunca se queda esperando a la red: la búsqueda de versiones (curl) corre como proceso hijo leído en el mismo
bucle, así que una conversación de voz nunca se queda parada.

**Clave de cifrado.** La cámara arranca sin ninguna y lo dice (`api_encryption_provisionable`): al añadirla, Home Assistant
genera una clave y se la da a la cámara, que la guarda en `burbumara.conf` y desde entonces solo acepta conexiones cifradas.
Nadie copia ni ve la clave. Borrarla es un ajuste (`burbumara-conf`), para una cámara que se lleva a otro Home Assistant.

**Compatibilidad.** El contrato es el `api.proto` de ESPHome. El banco se conecta con **aioesphomeapi**, la biblioteca que
usa el propio Home Assistant, así que cada mensaje lo comprueba el descodificador de verdad; una pasada completa añade además
la cámara a un Home Assistant real en un contenedor (descubrimiento, entrega de la clave, entity id, el reproductor y el
satélite).

### Migración

1. Primero se avisa a la sesión de Home Assistant: las entidades MQTT de las dos cámaras se quitan cuando entra el firmware
   nuevo.
2. La única entidad que usan hoy las automatizaciones es `switch.burbumara_ventana_camara` (los scripts *Buenas noches* y
   *Buenos días*): el dispositivo ESPHome conserva el nombre del dispositivo y el de la entidad, así que el id sigue igual.
3. Los ajustes de MQTT (`MQTT_*`) de `burbumara.conf` se dejan como están y se ignoran.
