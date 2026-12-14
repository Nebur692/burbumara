"""Checks the microphone chain on the bench (banco.sh): reads 16 kHz mono
s16le PCM decoded from /ch0 while fakempi plays its room (8 s cycles: 2 s of
a 1 kHz "voice" at -44 dBFS RMS, half a second of a 500 Hz shout at
-11 dBFS RMS, quiet the rest; a 20 Hz rumble at -33 dBFS RMS throughout).
Skips the first 16 s (the level control rises 3 dB/s, only while there is
sound). Prints the measures and exits 1 if one is off."""
import math, sys

pcm = open(sys.argv[1], "rb").read()
x = [int.from_bytes(pcm[i:i + 2], "little", signed=True) for i in range(0, len(pcm) - 1, 2)]
sr = 16000
x = x[16 * sr:]
if len(x) < 16 * sr:
    print("micro: solo %.1f s de audio" % (len(x) / sr)); sys.exit(1)

def db(v): return 20 * math.log10(v / 32768 + 1e-12)
def rms(s): return math.sqrt(sum(v * v for v in s) / len(s))
def tone(s, f):  # RMS of the component at f (Goertzel)
    k = 2 * math.cos(2 * math.pi * f / sr); a = b = 0.0
    for v in s: a, b = v + k * a - b, a
    return math.sqrt(max(a * a + b * b - k * a * b, 0)) * math.sqrt(2) / len(s)

# 100 ms blocks: voice where the 1 kHz tone stands out (measured by the tone
# itself, so rumble does not count), the shout where the 500 Hz one does, the
# quiet the lowest third by level (the stream's start is not aligned with the
# cycles). Rumble is measured away from the shout: its leakage would count.
blk = [x[i:i + sr // 10] for i in range(0, len(x) - sr // 10, sr // 10)]
t1 = [tone(b, 1000) for b in blk]
t5 = [tone(b, 500) for b in blk]
vi = [i for i in range(len(blk)) if t1[i] > 30 and t1[i] > 3 * t5[i]]
gi = [i for i in range(len(blk)) if t5[i] > 30 and t5[i] > 3 * t1[i]]
calma = sorted(blk, key=rms)[:len(blk) // 3]
if not vi or not gi:
    print("micro: no aparecen la voz (%d) o el grito (%d)" % (len(vi), len(gi))); sys.exit(1)
vl = sorted(db(t1[i]) for i in vi)
vm = db(sum(t1[i] for i in vi) / len(vi))
vmin = vl[len(vl) * 15 // 100]  # the block edges of each burst are partial
cm = db(max(rms(b) for b in calma))
ret = db(max(tone(blk[i], 20) for i in range(len(blk)) if i not in gi and i - 1 not in gi and i + 1 not in gi))
pico = db(max(abs(v) for v in x))
print("micro: voz %.1f dBFS RMS (la más baja %.1f, %d bloques), grito %d bloques, silencio %.1f, 20 Hz %.1f, pico %.1f"
      % (vm, vmin, len(vi), len(gi), cm, ret, pico))
bad = []
if not -30 <= vm <= -21: bad.append("la voz no llega a -25 dBFS")
if vmin < -31: bad.append("tras el grito la voz se queda baja")
if cm > -54: bad.append("el silencio pasa de -54 dBFS")
if ret > -55: bad.append("el retumbe de 20 Hz sigue")
if pico > -0.5: bad.append("satura")
for b in bad: print("micro MAL:", b)
sys.exit(1 if bad else 0)
