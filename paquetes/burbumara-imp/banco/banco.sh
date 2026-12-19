#!/bin/sh
# Test bench for burbumara-imp: prudynt on libimp.so on a fake HiSilicon MPI,
# on the build machine (x86, Alpine/musl), no camera involved.
#
# Runs inside a container with:
#   /imp      paquetes/burbumara-imp           (read-only)
#   /divinus  Divinus source at the pinned commit
#   /hdr      ingenic-headers at the pinned commit
#   /prudynt  prudynt-t, patched as for the cameras
#   /jct      jct source
#   /cfg      the camera's capa directory (prudynt.json, placa.conf)
#   /placa    paquetes/burbumara-placa
#   /dn       Thingino's daynightd.c at the pinned commit
#   /pdn      parches/thingino-daynightd (our 0100, as on the Thingino cameras)
#   /out      work and results
#
# vuelta.py (beside this script) is the two-way talk client.
#
# Prints "BANCO OK" or "BANCO MAL: <reasons>" as its last line.
set -u
OUT=/out
LIB=$OUT/lib
DATA=$OUT/data
FAIL=""
fail() { FAIL="$FAIL $1;"; echo "FALLO: $1"; }

apk add -q build-base linux-headers opus-dev curl-dev ffmpeg python3 >/dev/null || { echo "BANCO MAL: apk"; exit 1; }
rm -rf "$OUT"/*
mkdir -p "$LIB" "$DATA" "$OUT/obj"

echo "== libimp"
# char without sign, as on the camera (ARM): the bench runs on x86, where it
# has one, and would hide code that depends on it
make -s -C /imp/src HAL_ANY=1 CFLAGS="-O2 -funsigned-char" O="$OUT/imp" DIVINUS=/divinus/src IMP_HEADERS=/hdr/T31/1.1.6/en \
	|| { echo "BANCO MAL: libimp no compila"; exit 1; }
cp "$OUT"/imp/*.so "$LIB"/

echo "== MPI falsa"
DIV="-I/divinus/src -I/divinus/src/hal -I/divinus/src/hal/hisi -w"
gcc -O1 -fPIC -shared $DIV /imp/banco/fakempi.c -o "$LIB/libmpi.so" -lm -lpthread || { echo "BANCO MAL: fakempi"; exit 1; }
for n in libisp.so lib_hiae.so lib_hiawb.so lib_hiir_auto.so lib_hildci.so lib_hidehaze.so \
	lib_hidrc.so libsecurec.so libupvqe.so libdnvqe.so libVoiceEngine.so; do
	ln -sf libmpi.so "$LIB/$n"
done
gcc -O1 -fPIC -shared $DIV /imp/banco/fakesns.c -o "$LIB/libsns_f22.so" || { echo "BANCO MAL: fakesns"; exit 1; }
gcc -O1 -fPIC -shared /imp/banco/preload.c -o "$LIB/preload.so" -ldl || { echo "BANCO MAL: preload"; exit 1; }
cp /imp/banco/jxf22_i2c_1080p.ini "$DATA/sensor.ini"

echo "== clips"
ff() { ffmpeg -loglevel error -y "$@"; }
ff -f lavfi -i testsrc2=size=1920x1080:rate=15 -t 6 -c:v libx264 -profile:v high -g 15 -bf 0 -bsf:v h264_mp4toannexb "$DATA/main.264"
ff -f lavfi -i testsrc2=size=640x360:rate=5 -t 12 -c:v libx264 -profile:v main -g 5 -bf 0 "$DATA/sub.264"
ff -f lavfi -i testsrc2=size=1920x1080:rate=15 -t 6 -c:v libx265 -x265-params "keyint=15:bframes=0:log-level=error" "$DATA/main.265"
ff -f lavfi -i testsrc2=size=1920x1080 -frames:v 1 "$DATA/snap.jpg"

echo "== prudynt"
P=/prudynt
sed 's/COMMIT_TAG/"banco"/g' $P/src/util/version.tpl.hpp > $OUT/version.hpp
INC="-I$P/src -I$OUT -I/hdr/T31/1.1.6/en -I/hdr/T31/1.1.6/en/imp -I/hdr/T31/1.1.6/en/sysutils -I/jct/src"
# -fsigned-char as in the package (prudynt is written for signed char)
DEF="-fsigned-char -DPLATFORM_T31 -DBINARY_DYNAMIC -DNO_OPENSSL=1 -DUSE_AAC=0 -DUSE_OPUS=1 -DUSE_MP3=0 -DUSE_FLAC=0"
n=0
for f in $(find $P/src -name '*.cpp' ! -name prudyntctl.cpp) $(find $P/src -name '*.c'); do
	o=$OUT/obj/$(echo "$f" | tr / _).o
	case "$f" in
	*.cpp) g++ -std=c++20 -O1 -w $DEF $INC -c "$f" -o "$o" & ;;
	*.c) gcc -O1 -w $DEF $INC -c "$f" -o "$o" & ;;
	esac
	n=$((n + 1))
	[ $((n % 3)) -eq 0 ] && wait
done
wait
for f in /jct/src/json_config.c /jct/src/json_parse.c /jct/src/json_serialize.c \
	/jct/src/json_value.c /jct/src/jsonpath.c; do
	gcc -O1 -w -I/jct/src -c "$f" -o "$OUT/obj/jct_$(basename "$f").o"
done
g++ -o $OUT/prudynt $OUT/obj/*.o -L$LIB -limp -lalog -laudioProcess -lsysutils -lmuslshim \
	-lopus -lcurl -latomic -lpthread -ldl -lrt || { echo "BANCO MAL: prudynt no enlaza"; exit 1; }
# day/night: prudyntctl, jct (the script reads its settings with it) and
# Thingino's daynightd, built as burbumara-placa builds it
g++ -O1 -w $P/src/prudyntctl.cpp -o /usr/bin/prudyntctl || { echo "BANCO MAL: prudyntctl"; exit 1; }
cp -r /jct $OUT/jct-src && make -s -C $OUT/jct-src jct >/dev/null && install -m 755 $OUT/jct-src/jct /usr/bin/jct ||
	{ echo "BANCO MAL: jct"; exit 1; }
mkdir -p $OUT/dn/files && cp /dn/daynightd.c $OUT/dn/files/ &&
	patch -s -p1 -d $OUT/dn </pdn/0100-burbumara-luz.patch || { echo "BANCO MAL: el parche 0100 de daynightd"; exit 1; }
[ "$(grep -c -e '"light ir850 off"' -e '"light ir850 on"' $OUT/dn/files/daynightd.c)" = 2 ] &&
	sed -i -e 's/"light ir850 off"/"burbumara-daynight ir off"/' -e 's/"light ir850 on"/"burbumara-daynight ir on"/' \
		$OUT/dn/files/daynightd.c && ! grep -q '"light ' $OUT/dn/files/daynightd.c || { echo "BANCO MAL: light en daynightd"; exit 1; }
gcc -O1 -I/jct/src -I$OUT/dn/files '-DISP_M0_PATH="/run/burbumara/isp-m0"' $OUT/dn/files/daynightd.c $OUT/obj/jct_*.o \
	-o /usr/sbin/daynightd -lm || { echo "BANCO MAL: daynightd"; exit 1; }
# the camera takes its RTSP credentials from its own configuration; the bench
# uses its own
sed 's/"rtsp": {/"rtsp": { "username": "banco", "password": "banco",/' /cfg/prudynt.json >$OUT/prudynt.json
cp $OUT/prudynt.json $OUT/prudynt.rack.json

cd $OUT
export LD_LIBRARY_PATH=$LIB BURBUMARA_SENSOR_INI=$DATA/sensor.ini BANCO_DATA=$DATA BANCO_OUT=$OUT \
	BURBUMARA_IMP_DEBUG=1 BURBUMARA_MIC_INPUT=in0 BURBUMARA_MIC_BOOST=1 BURBUMARA_MIC_NR=hisi
RTSP=rtsp://banco:banco@127.0.0.1:554

# arranca <log>: prudynt with ./prudynt.json, as on the camera
arranca() {
	LOG=$OUT/$1
	LD_PRELOAD=$LIB/preload.so ./prudynt >$LOG 2>&1 &
	PID=$!
	sleep 12
	kill -0 $PID 2>/dev/null || fail "prudynt se ha parado ($1)"
}
para() {
	kill $PID 2>/dev/null
	sleep 3
	kill -9 $PID 2>/dev/null
	grep 'BANCO-ERROR' $LOG && fail "la MPI falsa ha visto un uso incorrecto ($(basename $LOG))"
	grep -iE 'segmentation|abort|double free' $LOG && fail "prudynt ha caído ($(basename $LOG))"
}
# graba <channel> <file> <seconds>: video only (the subtitle track has no
# packets until text is sent, and ffmpeg would wait for it)
graba() {
	timeout 30 ffmpeg -loglevel error -rtsp_transport tcp -i "$RTSP/$1" -map 0:v -t $3 -c copy -y $2 2>$2.err
}
# relieve <file>: the most detail in any frame, as its luma range (YMAX -
# YMIN). prudynt's privacy cover is a flat grey frame (DC prediction, no
# residual): about 0. The test clips: well over 100.
relieve() {
	ffmpeg -v error -i $1 -vf signalstats,metadata=print:file=- -f null - 2>/dev/null |
		awk -F= '/YMIN=/ { mn = $2 } /YMAX=/ { r = $2 - mn; if (r > m) m = r } END { print m + 0 }'
}

echo "== arranque (la configuración del rack)"
arranca prudynt.log
# the microphone's noise reduction as Xiaomi's firmware sets it (ANR only, its
# own intensity and threshold), with the capture's rate and frame
grep -q 'VQE talk mask 0x20 rate 16000 frame 640 anr 15/60' $LOG || fail "la reducción de ruido de HiSilicon no se configura como la de Xiaomi"
grep -q 'VQE on' $LOG || fail "la reducción de ruido de HiSilicon no se enciende"
# the speaker's device stays closed while nothing plays (running empty, it
# clicks into the microphone every 20 ms)
grep -q 'AO open' $LOG && fail "el altavoz se abre sin nada que sonar"
for ch in ch0 ch1; do
	timeout 20 ffprobe -v error -rtsp_transport tcp -show_entries stream=codec_name,width,height \
		-of csv=p=0 "$RTSP/$ch" >$OUT/$ch.probe 2>&1
	echo "$ch: $(tr '\n' ' ' <$OUT/$ch.probe)"
	timeout 30 ffmpeg -loglevel error -rtsp_transport tcp -i "$RTSP/$ch" -map 0:v -map 0:a? -t 6 -c copy -y $OUT/$ch.mkv 2>$OUT/$ch.err
	frames=$(ffprobe -v error -count_frames -select_streams v:0 -show_entries stream=nb_read_frames \
		-of csv=p=0 $OUT/$ch.mkv 2>/dev/null)
	ffmpeg -v error -i $OUT/$ch.mkv -f null - >$OUT/$ch.dec 2>&1
	dec=$(wc -l <$OUT/$ch.dec)
	echo "$ch: $frames fotogramas en 6 s, $dec errores al decodificar"
	[ "${frames:-0}" -gt 0 ] || fail "$ch sin vídeo"
	[ "$dec" -eq 0 ] || { head -5 $OUT/$ch.dec; fail "$ch con errores al decodificar"; }
done
grep -q 'hevc,1920,1080' $OUT/ch0.probe || fail "ch0 no es H.265 1920x1080"
grep -q 'h264,640,360' $OUT/ch1.probe || fail "ch1 no es H.264 640x360"
grep -q 'opus' $OUT/ch0.probe || fail "ch0 sin audio Opus"

# the microphone chain (our 0109): fakempi plays a room with a distant voice,
# a shout, rumble and hiss; /ch0 must carry the voice near -25 dBFS (also
# right after the shout), no rumble, no clipping, and
# pauses under -54 dBFS (Frigate's min_volume is 100, about -50)
echo "== cadena del micro (paso alto y control de nivel propios)"
micro() {
	timeout 60 ffmpeg -loglevel error -rtsp_transport tcp -i "$RTSP/ch0" -map 0:a -t 40 \
		-ar 16000 -ac 1 -f s16le -y $OUT/$1 2>$OUT/$1.err
	python3 /imp/banco/micro.py $OUT/$1
}
micro micro.raw || fail "la cadena del micro no deja la voz, el retumbe o el silencio como debe"

# the codec's analogue path (burbumara-imp, hisi.c): the board's input and
# boost (BURBUMARA_MIC_INPUT/BOOST, from placa.conf; here in0 and on), the
# ADC's high-pass, and prudynt's mic_gain as Ingenic's dB (-18 + 1.5 x gain)
# to the codec's 2 dB steps: at start, and live at the top and the bottom
echo "== códec del micro (entrada, refuerzo, paso alto y ganancia)"
ac() { grep -c "^ACODEC $1 $2\$" $OUT/acodec.log 2>/dev/null; }
g=$(sed -n "s/.*IMP_AI_SetGain([0-9]*, 0, \([0-9]*\)).*/\1/p" $OUT/prudynt.log | head -1)
# in tenths of a dB, in the shell (busybox awk left the nested ?: empty)
want=
if [ -n "$g" ]; then
	d=$((15 * g - 180))
	if [ $d -le -10 ]; then want=16; elif [ $d -ge 300 ]; then want=15; else want=$(((d + 10) / 20)); fi
fi
echo "mic_gain ${g:-?} -> código ${want:-?}; $(tr '\n' ' ' <$OUT/acodec.log 2>/dev/null)"
[ "$(ac 6 0)" -ge 1 ] || fail "el códec no recibe la entrada del micro de la placa (in0)"
[ "$(ac 20 1)" -ge 1 ] && [ "$(ac 21 1)" -ge 1 ] || fail "el códec no recibe el refuerzo de la placa"
[ "$(ac 35 1)" -ge 1 ] || fail "el códec no enciende su paso alto"
[ -n "$want" ] && [ "$(ac 10 $want)" -ge 1 ] && [ "$(ac 11 $want)" -ge 1 ] || fail "el códec no recibe la ganancia de prudynt (${g:-?})"
for v in 31:14 0:16; do
	prudyntctl json "{\"audio\":{\"mic_gain\":${v%:*}}}" >/dev/null
	sleep 1
	[ "$(tail -2 $OUT/acodec.log | grep -c "^ACODEC 1[01] ${v#*:}\$")" = 2 ] ||
		fail "mic_gain ${v%:*} en caliente no deja el código ${v#*:} en el códec"
done
echo "en caliente: $(tail -4 $OUT/acodec.log | tr '\n' ' ')"
prudyntctl json "{\"audio\":{\"mic_gain\":${g:-25}}}" >/dev/null

# the GOP the encoder gets must be the one in prudynt.json: Ingenic's libimp
# multiplies it by SetDefaultParam's uMaxSameSenceCnt (as burbumara-imp does),
# and with prudynt's 2 a gop of 15 gave an I frame every 30 on the T31
echo "== GOP (una imagen completa cada <gop> fotogramas)"
for s in 0 1; do
	want=$(jct prudynt.json get stream$s.gop 2>/dev/null)
	got=$(sed -n "s/.*VENC $s: .*, gop \([0-9]*\),.*/\1/p" $OUT/prudynt.log | head -1)
	echo "ch$s: gop en prudynt.json ${want:-?}, el codificador recibe ${got:-?}"
	[ -n "$want" ] && [ "$got" = "$want" ] || fail "ch$s recibe gop ${got:-?} y prudynt.json pide ${want:-?}"
done

echo "== medidor de luz (lo que lee daynightd)"
# daynightd's thresholds: night above 550000, day below 350000 (log2 of the
# exposure, x65536). The fake ISP answers a bright or a dark scene.
M=/run/burbumara/isp-m0
ev() { awk -F': ' '/^ISP EV value log2:/ { print $2 }' $M 2>/dev/null; }
[ -s $M ] || fail "el medidor no escribe $M"
d=$(ev)
echo "día: log2 del EV ${d:-?}; $(grep 'Runing Mode' $M 2>/dev/null)"
[ -n "$d" ] && [ "$d" -gt 100000 ] && [ "$d" -lt 350000 ] || fail "de día el medidor no queda bajo el umbral de día"
grep -q 'Runing Mode : Day' $M || fail "el medidor no dice Day"
echo noche >$OUT/escena
sleep 3
n=$(ev)
echo "noche: log2 del EV ${n:-?}"
[ -n "$n" ] && [ "$n" -gt 550000 ] || fail "de noche el medidor no pasa el umbral de noche"
# the colour of the light, which our 0100 compares with its own night
wbn=$(awk -F": " '/^ISP WB weighted (rgain|bgain):/ { printf "%s ", $2 }' $M)
echo "noche: balance de blancos R/B ${wbn:-?}"
[ -n "$wbn" ] || fail "el medidor no escribe el balance de blancos"
rm -f $OUT/escena
sleep 3
d=$(ev)
echo "vuelta al día: log2 del EV ${d:-?}"
[ -n "$d" ] && [ "$d" -lt 350000 ] || fail "el medidor no vuelve al día"
wbd=$(awk -F": " '/^ISP WB weighted (rgain|bgain):/ { printf "%s ", $2 }' $M)
echo "día: balance de blancos R/B ${wbd:-?}"
[ -n "$wbd" ] && [ "$wbd" != "$wbn" ] || fail "el balance de blancos no cambia con la luz"

echo "== día y noche (daynightd de Thingino y burbumara-daynight)"
# The real daemon and the real script, as installed by burbumara-placa; the
# GPIOs go to a directory of the bench, with every write in order.
mkdir -p /etc/burbumara /usr/lib/burbumara
cp /placa/files/daynight.json /etc/burbumara/
cp /cfg/placa.conf /etc/burbumara/
cp /placa/files/placa.sh /usr/lib/burbumara/
install -m 755 /placa/files/burbumara-daynight /usr/sbin/burbumara-daynight
. /usr/lib/burbumara/placa.sh
export BURBUMARA_GPIO=$OUT/gpio BURBUMARA_GPIO_TRAZA=$OUT/gpio.traza
for p in $IRCUT_DAY_PIN $IRCUT_NIGHT_PIN $IRLED_PIN $SPEAKER_PIN; do mkdir -p $BURBUMARA_GPIO/gpio$p; done
: >$BURBUMARA_GPIO_TRAZA
# the filter's writes, as the board drives it (placa.conf IRCUT_MODE)
if [ "$IRCUT_MODE" = level ]; then
	FILTRO_FUERA="$IRCUT_DAY_PIN=1 $IRCUT_NIGHT_PIN=1"
	FILTRO_DENTRO="$IRCUT_DAY_PIN=0 $IRCUT_NIGHT_PIN=0"
else
	FILTRO_FUERA="$IRCUT_DAY_PIN=0 $IRCUT_NIGHT_PIN=1 $IRCUT_DAY_PIN=0 $IRCUT_NIGHT_PIN=0"
	FILTRO_DENTRO="$IRCUT_NIGHT_PIN=0 $IRCUT_DAY_PIN=1 $IRCUT_DAY_PIN=0 $IRCUT_NIGHT_PIN=0"
fi
gpio() { cat $BURBUMARA_GPIO/gpio$1/value 2>/dev/null; }
# prudynt's colour, asked the way burbumara-daynight asks
modo() { prudyntctl json '{"image":{"running_mode":null}}' | tr -d ' ' | sed -n 's/.*"running_mode":\([0-9]*\).*/\1/p'; }
# espera <mode>: up to 90 s for daynightd to record it (our 0100 decides on
# readings that stand still, then 5 s; back to day it probes with the IR off)
espera() {
	i=0
	while [ "$(cat /run/thingino/daynight_mode 2>/dev/null)" != "$1" ] && [ $i -lt 90 ]; do sleep 1; i=$((i + 1)); done
	[ "$(cat /run/thingino/daynight_mode 2>/dev/null)" = "$1" ]
}
daynightd -f -c /etc/burbumara/daynight.json >$OUT/daynightd.log 2>&1 &
DN=$!
espera day || fail "daynightd no decide día con la escena clara"
echo "día: modo $(cat /run/thingino/daynight_mode 2>/dev/null), color $(modo), LED $(gpio $IRLED_PIN)"
[ "$(modo)" = 0 ] || fail "de día prudynt no está en color"
[ "$(gpio $IRLED_PIN)" = "$(pin_off $IRLED_ON)" ] || fail "de día el LED infrarrojo no está apagado"
: >$BURBUMARA_GPIO_TRAZA
echo noche >$OUT/escena
espera night || fail "daynightd no pasa a noche con la escena oscura"
echo "noche: color $(modo), LED $(gpio $IRLED_PIN), GPIO $(tr '\n' ' ' <$BURBUMARA_GPIO_TRAZA)"
[ "$(modo)" = 1 ] || fail "de noche prudynt no pasa a blanco y negro"
# the filter out, and only then the LEDs on
[ "$(tr '\n' ' ' <$BURBUMARA_GPIO_TRAZA)" = "$FILTRO_FUERA $IRLED_PIN=$IRLED_ON " ] ||
	fail "de noche el filtro y el LED no van en su orden"
# a prudynt that restarts at night must come back in black and white
# while prudynt restarts there is no reading, and daynightd says so: that
# stretch is left out of the error check below, and only that stretch
n1=$(wc -l <$OUT/daynightd.log)
para
arranca prudynt-resync.log
burbumara-daynight resync
i=0; while [ ! -s /run/burbumara/isp-m0 ] && [ $i -lt 20 ]; do sleep 1; i=$((i + 1)); done
sleep 2
n2=$(wc -l <$OUT/daynightd.log)
echo "prudynt reiniciado de noche: color $(modo)"
[ "$(modo)" = 1 ] || fail "prudynt reiniciado de noche no vuelve a blanco y negro"
: >$BURBUMARA_GPIO_TRAZA
rm -f $OUT/escena
espera day || fail "daynightd no vuelve a día"
echo "vuelta al día: color $(modo), GPIO $(tr '\n' ' ' <$BURBUMARA_GPIO_TRAZA)"
[ "$(modo)" = 0 ] || fail "de vuelta al día prudynt no vuelve al color"
# the IR-off probe of our 0100 (the LEDs off, the scene read on its own
# light), then the day: the LEDs off again, then the filter in
[ "$(tr '\n' ' ' <$BURBUMARA_GPIO_TRAZA)" = "$IRLED_PIN=$(pin_off $IRLED_ON) $IRLED_PIN=$(pin_off $IRLED_ON) $FILTRO_DENTRO " ] ||
	fail "de día el LED y el filtro no van en su orden"
kill $DN 2>/dev/null
# IR_LEDS from Home Assistant: the LEDs alone, the filter left as it is
: >$BURBUMARA_GPIO_TRAZA
burbumara-daynight ir on && burbumara-daynight ir off
echo "ir on, ir off: GPIO $(tr '\n' ' ' <$BURBUMARA_GPIO_TRAZA)"
[ "$(tr '\n' ' ' <$BURBUMARA_GPIO_TRAZA)" = "$IRLED_PIN=$IRLED_ON $IRLED_PIN=$(pin_off $IRLED_ON) " ] ||
	fail "ir on/off no mueve solo el LED"
awk -v a="$n1" -v b="$n2" 'NR <= a || NR > b' $OUT/daynightd.log | grep -iE 'error|failed' && fail "daynightd registra errores"
echo "daynightd: $((n2 - n1)) líneas mientras prudynt reiniciaba, fuera de la comprobación"

echo "== altavoz"
# one second of a 440 Hz tone, played the way the play script and Home
# Assistant do: a PLAY order on the playback pipe
ffmpeg -v error -f lavfi -i sine=frequency=440:duration=1 -ar 16000 -ac 1 -c:a pcm_s16le -y $OUT/tono.wav
before=$(stat -c %s $OUT/ao.raw 2>/dev/null || echo 0)
echo "PLAY path=$OUT/tono.wav" >/run/prudynt/audio_out
sleep 4
after=$(stat -c %s $OUT/ao.raw 2>/dev/null || echo 0)
echo "altavoz: $((after - before)) bytes al AO"
# 1 s at 16 kHz, 16 bits: 32000 bytes, give or take the last frame
[ $((after - before)) -ge 28000 ] || fail "el altavoz no recibe el sonido"
[ $((after - before)) -le 36000 ] || fail "el altavoz recibe más de lo enviado"
[ "$(grep -c 'AO open' $LOG)" = 1 ] || fail "el altavoz no se abre una vez para el sonido"
sleep 1
# 1 s of tone, then 2 s with nothing: closed (and only then)
grep -q 'AO closed' $LOG || fail "el altavoz no se cierra al acabar el sonido"

echo "== conversación (vuelta de audio, como Frigate)"
# one second of tone in G.711 u-law, sent the way go2rtc sends talk: ONVIF
# backchannel, RTP over the RTSP connection; it reaches the AO through ADEC
ffmpeg -v error -f lavfi -i sine=frequency=440:duration=1 -ar 8000 -ac 1 -f mulaw -y $OUT/tono.ulaw
before=$(stat -c %s $OUT/ao.raw 2>/dev/null || echo 0)
timeout 20 python3 /imp/banco/vuelta.py "$RTSP/ch0" $OUT/tono.ulaw || fail "la vuelta de audio no entra"
sleep 3
after=$(stat -c %s $OUT/ao.raw 2>/dev/null || echo 0)
echo "conversación: $((after - before)) bytes al AO"
# 1 s at the AO's 16 kHz, 16 bits: 32000 bytes, give or take a frame
[ $((after - before)) -ge 28000 ] || fail "la vuelta de audio no llega al altavoz"
[ $((after - before)) -le 36000 ] || fail "la vuelta de audio llega con más de lo enviado"

echo "== privacidad con H.265 (la configuración del rack)"
# prudynt only builds its black cover in H.264: with an H.265 stream it must
# refuse and leave every stream as it was, not cut one and not the other
echo "PRIVACY channel=all value=1" >/run/prudynt/video_ctrl
sleep 2
graba ch1 $OUT/priv265.mkv 3
l=$(relieve $OUT/priv265.mkv)
echo "privacidad H.265: relieve ${l:-?}"
grep -q 'privacy could not cover every stream' $LOG || fail "con H.265 la privacidad no se rechaza"
[ -e /run/prudynt/privacy.active ] && fail "con H.265 queda la marca de privacidad sin tapar"
[ "${l:-0}" -gt 50 ] || fail "con H.265 la privacidad rechazada deja la imagen tapada"
para
# a stale reading would keep daynightd deciding on a picture that is gone
[ -e /run/burbumara/isp-m0 ] && fail "al parar prudynt queda la lectura del medidor"

echo "== privacidad con H.264"
# the first stream (ch0) in H.264; awk, since busybox sed has no 0,/re/
awk '!done && /"format": "H265"/ { sub(/H265/, "H264"); done = 1 } { print }' $OUT/prudynt.rack.json >$OUT/prudynt.json
grep -q '"format": "H265"' $OUT/prudynt.json && fail "la segunda pasada no ha quedado toda en H.264"
export BURBUMARA_MIC_NR=
arranca prudynt-h264.log
grep -q 'VQE' $LOG && fail "sin MIC_NR en la placa se enciende igual la reducción de ruido"
export BURBUMARA_MIC_NR=hisi
graba ch0 $OUT/antes264.mkv 2
l=$(relieve $OUT/antes264.mkv)
echo "antes de la privacidad: relieve ${l:-?}"
[ "${l:-0}" -gt 50 ] || fail "sin privacidad la imagen ya sale plana: la prueba no distinguiría"
echo "PRIVACY channel=all value=1" >/run/prudynt/video_ctrl
sleep 2
for ch in ch0 ch1; do
	graba $ch $OUT/priv264-$ch.mkv 3
	l=$(relieve $OUT/priv264-$ch.mkv)
	echo "privacidad H.264 $ch: relieve ${l:-?}"
	[ -n "$l" ] && [ "$l" -le 4 ] || fail "la privacidad no tapa $ch"
done
[ -e /run/prudynt/privacy.active ] || fail "la privacidad no deja su marca en /run/prudynt"
echo "PRIVACY channel=all value=0" >/run/prudynt/video_ctrl
sleep 2
[ -e /run/prudynt/privacy.active ] && fail "la privacidad no se quita"
graba ch0 $OUT/despues264.mkv 2
l=$(relieve $OUT/despues264.mkv)
echo "después de la privacidad: relieve ${l:-?}"
[ "${l:-0}" -gt 50 ] || fail "al quitar la privacidad no vuelve la imagen"
para


# the same measure without the chain must fail: it proves it measures it
echo "== cadena del micro apagada (la medida tiene que verlo)"
cp prudynt.rack.json prudynt.json
jct prudynt.json set audio.mic_high_pass_filter false >/dev/null
jct prudynt.json set audio.mic_agc_enabled false >/dev/null
arranca prudynt-sin-micro.log
micro micro-sin.raw && fail "sin paso alto ni control de nivel la medida del micro sigue en verde"
para

if [ -z "$FAIL" ]; then echo "BANCO OK"; else echo "BANCO MAL:$FAIL"; fi
