#!/bin/bash
# Test bench for the RTP timestamps that never go back to 0 (BurbuReloj.hpp).
#
#   herramientas/banco-reloj.sh [c++ compiler]
#
# Takes src/network/rtsp/BurbuReloj.hpp out of our prudynt patch, exactly as
# it ships, and checks: the RTP origin taken from the wall clock against an
# exact 128-bit reference (90 kHz video, 48 kHz OPUS, 16 kHz, today's dates,
# the epoch and a negative clock); that it advances by the real time gone
# (one frame, the 23.5 min session of 12-12, a day); that a new session
# after a restart, a camera reboot or a reconnection is AHEAD of the last
# packet of the one before, as an RTP receiver unwraps it, also across the
# 32-bit wrap; the port opening (synced, not yet, the 60 s limit and one
# second before it); and that the patch uses all of it where prudynt makes
# its timestamps. Prints OK/FAIL per case and exits 1 if any case fails.
#
# BurbuMara (c) Nebur692 - GPL-2.0
set -u
CXX=${1:-g++}
REPO=$(cd "$(dirname "$0")/.." && pwd)
PATCH=$REPO/parches/prudynt-t/0105-burbumara-rtp-sin-volver-a-cero.patch
BASE=$(mktemp -d "${TMPDIR:-/tmp}/burbumara-banco-reloj.XXXXXX")
trap 'rm -r -- "${BASE:?}"' EXIT
fails=0
ok() { echo "OK    $1"; }
ko() { echo "FAIL  $1"; fails=$((fails + 1)); }

# The new file in the patch: its lines start with "+" after its "+++" line.
awk '/^\+\+\+ b\/src\/network\/rtsp\/BurbuReloj.hpp/{on=1; next}
     on && /^diff /{exit}
     on && /^@@/{next}
     on && /^\+/{print substr($0, 2)}' "$PATCH" >"$BASE/BurbuReloj.hpp"
grep -q "rtpBase" "$BASE/BurbuReloj.hpp" || { echo "FAIL BurbuReloj.hpp not found in $PATCH"; exit 1; }

cat >"$BASE/banco.cpp" <<'EOF'
#include "BurbuReloj.hpp"
#include <cstdio>
#include <fcntl.h>
using namespace burbu_reloj;
static int fails = 0;
static void check(bool c, const char *what) {
    printf("%s  %s\n", c ? "OK  " : "FAIL", what);
    if (!c) fails++;
}
// Exact reference: wall_us * rate / 1e6, floor, modulo 2^32.
static uint32_t exact(int64_t w, uint32_t rate) {
    if (w < 0) w = 0;
    unsigned __int128 v = (unsigned __int128)w * rate / 1000000u;
    return (uint32_t)v;
}
// How an RTP receiver sees b after a: signed 32-bit difference.
static int64_t delta(uint32_t b, uint32_t a) { return (int32_t)(b - a); }

int main(int, char **argv) {
    const int64_t today = 1797098346000000LL;   // 12-12-2026 ~18:59 UTC
    const uint32_t rates[] = {90000, 48000, 16000};
    const int64_t walls[] = {0, 1, 999999, 1000000, today, today + 123457,
                             4102444800000000LL /* 2100 */};
    bool all = true;
    for (uint32_t r : rates)
        for (int64_t w : walls) all &= rtpBase(w, r) == exact(w, r);
    check(all, "origin = exact 128-bit value (90/48/16 kHz, epoch .. 2100)");
    check(rtpBase(-5, 90000) == 0, "a negative clock gives 0, not garbage");

    check(rtpBase(today + 66667, 90000) - rtpBase(today, 90000) == 6000,
          "one frame at 15 fps = 6000 ticks");
    check(rtpBase(today + 1410000000LL, 90000) - rtpBase(today, 90000) ==
              126900000u,
          "the 23.5 min session of 12-12 = 126.9 M ticks forward");
    check(rtpBase(today + 86400000000LL, 48000) - rtpBase(today, 48000) ==
              (uint32_t)(86400ULL * 48000),
          "a day at 48 kHz, modulo 2^32");

    // The bug of 12-12: a session lasts L, the next one starts gap later.
    struct { int64_t len_us, gap_us; const char *what; } c[] = {
        {1410000000LL, 2000000LL, "streamer restart after 23.5 min: next session ahead"},
        {1410000000LL, 120000000LL, "camera reboot (2 min off): next session ahead"},
        {5000000LL, 100000LL, "go2rtc reconnects 0.1 s later: next session ahead"},
        {3600000000LL * 12, 1000000LL, "after 12 h: still ahead"},
    };
    for (auto &k : c) {
        uint32_t b1 = rtpBase(today, 90000);
        uint32_t last = b1 + (uint32_t)((uint64_t)k.len_us * 9 / 100);
        uint32_t b2 = rtpBase(today + k.len_us + k.gap_us, 90000);
        int64_t d = delta(b2, last);
        check(d > 0 && d <= (k.gap_us * 9 / 100) + 1, k.what);
    }
    // Across the 32-bit wrap (every ~13.25 h at 90 kHz).
    int64_t wrap_us = (int64_t)((4294967296ULL - rtpBase(today, 90000)) * 100 / 9);
    uint32_t before = rtpBase(today + wrap_us - 66667, 90000);
    uint32_t after = rtpBase(today + wrap_us + 66667, 90000);
    check(after < before && delta(after, before) == 12000,
          "across the 32-bit wrap: forward by two frames as the receiver unwraps");

    // The port opening.
    const char *f = argv[1];
    unlink(f);
    check(!clockReady(f, 5, 60), "not synced, 5 s after boot: wait");
    check(!clockReady(f, 59, 60), "not synced, 59 s after boot: still wait");
    check(clockReady(f, 60, 60), "not synced, 60 s after boot: open anyway");
    close(open(f, O_CREAT | O_WRONLY, 0644));
    check(clockReady(f, 5, 60), "synced (ntpd's file): open");
    unlink(f);
    check(secondsSinceBoot() >= 0 && wallNowUs() > today - 86400000000LL * 365,
          "the clocks read");
    return fails ? 1 : 0;
}
EOF
if "$CXX" -std=c++17 -O2 -Wall -Wextra -Werror -I"$BASE" -o "$BASE/banco" "$BASE/banco.cpp" 2>"$BASE/cc.txt"; then
	ok "BurbuReloj.hpp builds with -Wall -Wextra -Werror"
	out=$("$BASE/banco" "$BASE/sync_success")
	echo "$out"
	fails=$((fails + $(printf '%s\n' "$out" | grep -c '^FAIL')))
else
	ko "BurbuReloj.hpp builds: $(head -3 "$BASE/cc.txt")"
fi

# Where prudynt makes its timestamps, the patch must use the origin.
has() { grep -qF -- "$2" "$PATCH" && ok "$1" || ko "$1"; }
has "PLAY takes the origin from the wall clock" "s->videoRtpBase = burbu_reloj::rtpBase(wall, 90000);"
has "PLAY: OPUS at 48 kHz for the audio origin" 'if (audioStreams_[0].config.codec == "OPUS") arate = 48000;'
has "RTP-Info and the first SR carry the origin" "if (!s->hasFrameRtpTs) s->videoRtp.timestamp = s->videoRtpBase;"
has "video packets: origin + time since the first frame" "+        uint32_t new_ts = s.videoRtpBase + static_cast<uint32_t>(rel_us * 9LL / 100LL);"
has "audio packets: origin + time since the first frame" "+        uint32_t new_ts = s.audioRtpBase + static_cast<uint32_t>("
has "audio anchor no longer keyed on timestamp 0" "+        if (!s.hasAudioRtpTs && s.startAnchor.tv_sec == 0"
has "the port waits for the clock" "+    if (!burbu_reloj::clockReady(BURBU_RELOJ_SYNC_FILE,"
grep -q '^-    if (listen(serverFd_, MAX_CLIENTS) < 0) {' "$PATCH" &&
	grep -q '^+    if (listen(serverFd_, MAX_CLIENTS) < 0) {' "$PATCH" &&
	ok "listen() moved from start() to after the wait" || ko "listen() moved from start() to after the wait"

echo "---"
[ $fails -eq 0 ] && echo "ALL OK" || { echo "$fails FAILED"; exit 1; }
