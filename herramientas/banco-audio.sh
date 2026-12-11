#!/bin/bash
# Test bench for the talk-audio and Opus timestamp helpers in prudynt.
#
#   herramientas/banco-audio.sh [c++ compiler]
#
# Takes src/network/rtsp/BurbuRtp.hpp out of our prudynt patch, exactly as
# it ships, and runs every case on the host: RTP header parsing (CSRCs,
# extension, padding, broken packets), talk packet order (in order,
# repeated, late, lost, long gaps, sequence wrap), talk bursts (pauses in
# a session that stays open) and Opus RTP time
# (capture jitter, a frame-sized jump measured on the camera, clock drift,
# real gaps, timestamp wrap).
# Prints OK/FAIL per case and exits 1 if any case fails.
#
# BurbuMara (c) Nebur692 - GPL-2.0
set -u
CXX=${1:-g++}
REPO=$(cd "$(dirname "$0")/.." && pwd)
PATCH=$REPO/parches/prudynt-t/0102-burbumara-audio-opus.patch
BASE=$(mktemp -d "${TMPDIR:-/tmp}/burbumara-banco-audio.XXXXXX")
trap 'rm -r -- "${BASE:?}"' EXIT

# The new file in the patch: its lines start with "+" after its "+++" line.
awk '/^\+\+\+ b\/src\/network\/rtsp\/BurbuRtp.hpp/{on=1; next}
     on && /^diff --git/{exit}
     on && /^@@/{next}
     on && /^\+/{print substr($0, 2)}' "$PATCH" >"$BASE/BurbuRtp.hpp"
grep -q "namespace burbu" "$BASE/BurbuRtp.hpp" || { echo "FAIL BurbuRtp.hpp not found in $PATCH"; exit 1; }

cat >"$BASE/banco.cpp" <<'EOF'
#include "BurbuRtp.hpp"
#include <cstdio>
#include <cstdlib>
#include <vector>

static int fails = 0;
static void check(bool ok, const char *name) {
  std::printf("%s %s\n", ok ? "OK  " : "FAIL", name);
  if (!ok) fails++;
}

// RTP packet: flags byte, sequence, then the rest as given.
static std::vector<uint8_t> pkt(uint8_t b0, uint16_t seq,
                                std::vector<uint8_t> rest) {
  std::vector<uint8_t> p = {b0, 102, uint8_t(seq >> 8), uint8_t(seq),
                            0, 0, 0, 1, 0, 0, 0, 2};
  p.insert(p.end(), rest.begin(), rest.end());
  return p;
}

static bool parse(const std::vector<uint8_t> &p, size_t &off, size_t &len,
                  uint16_t &seq) {
  return burbu::rtpPayload(p.data(), p.size(), off, len, seq);
}

int main() {
  size_t off, len;
  uint16_t seq;

  // --- RTP header ---------------------------------------------------------
  auto p = pkt(0x80, 4660, {1, 2, 3, 4, 5});
  check(parse(p, off, len, seq) && off == 12 && len == 5 && seq == 4660,
        "rtp: plain header");
  p = pkt(0x82, 7, {0,0,0,9, 0,0,0,8, 0xAA, 0xBB});
  check(parse(p, off, len, seq) && off == 20 && len == 2 && p[off] == 0xAA,
        "rtp: two CSRCs skipped");
  p = pkt(0x90, 7, {0xBE, 0xDE, 0, 1, 0x10, 0x55, 0, 0, 0xAA, 0xBB, 0xCC});
  check(parse(p, off, len, seq) && off == 20 && len == 3 && p[off] == 0xAA,
        "rtp: one-word header extension skipped (WebRTC)");
  p = pkt(0x91, 7, {0,0,0,9, 0xBE,0xDE,0,2, 1,2,3,4,5,6,7,8, 0xAA});
  check(parse(p, off, len, seq) && off == 28 && len == 1 && p[off] == 0xAA,
        "rtp: CSRC and two-word extension skipped");
  p = pkt(0xA0, 7, {0xAA, 0xBB, 0, 0, 3});
  check(parse(p, off, len, seq) && off == 12 && len == 2,
        "rtp: padding left out");
  p = pkt(0xB0, 7, {0xBE, 0xDE, 0, 1, 1, 2, 3, 4, 0xAA, 0, 2});
  check(parse(p, off, len, seq) && off == 20 && len == 1 && p[off] == 0xAA,
        "rtp: extension and padding together");
  p = pkt(0x40, 7, {1, 2, 3});
  check(!parse(p, off, len, seq), "rtp: version 1 refused");
  p = pkt(0x80, 7, {});
  check(!parse(p, off, len, seq), "rtp: header with no payload refused");
  p.resize(11);
  check(!parse(p, off, len, seq), "rtp: shorter than a header refused");
  p = pkt(0x90, 7, {0xBE, 0xDE});
  check(!parse(p, off, len, seq), "rtp: cut extension header refused");
  p = pkt(0x90, 7, {0xBE, 0xDE, 0, 9, 1, 2});
  check(!parse(p, off, len, seq), "rtp: extension longer than packet refused");
  p = pkt(0x8F, 7, {1, 2, 3});
  check(!parse(p, off, len, seq), "rtp: CSRC list longer than packet refused");
  p = pkt(0xA0, 7, {0, 0, 3});
  check(!parse(p, off, len, seq), "rtp: all padding refused");
  p = pkt(0xA0, 7, {1, 2, 0});
  check(!parse(p, off, len, seq), "rtp: padding count 0 refused");
  p = pkt(0xA0, 7, {1, 2, 200});
  check(!parse(p, off, len, seq), "rtp: padding past the start refused");

  // --- talk packet order --------------------------------------------------
  burbu::SeqTracker t;
  check(t.next(100, 5) == 0, "order: first packet played");
  check(t.next(101, 5) == 0, "order: next one played");
  check(t.next(101, 5) == -1, "order: repeated one dropped");
  check(t.next(99, 5) == -1, "order: late one dropped");
  check(t.next(103, 5) == 1, "order: one lost, concealed");
  check(t.next(109, 5) == 5, "order: five lost, all concealed");
  check(t.next(116, 5) == 0, "order: six lost, not concealed");
  check(t.next(117, 5) == 0, "order: back in order after a long gap");
  t.reset();
  check(t.next(9, 5) == 0, "order: after reset any number starts again");
  t.reset();
  t.next(65534, 5);
  check(t.next(65535, 5) == 0 && t.next(0, 5) == 0, "order: wraps 65535 -> 0");
  check(t.next(65535, 5) == -1, "order: late one across the wrap dropped");
  check(t.next(2, 5) == 1, "order: loss across the wrap concealed");
  t.reset();
  t.next(65535, 5);
  check(t.next(1, 5) == 1, "order: loss right on the wrap concealed");

  // --- talk bursts over one long-lived session ----------------------------
  burbu::BurstClock b;
  check(!b.pausedBefore(1000, 500), "burst: first packet is no pause");
  check(!b.pausedBefore(1020, 500), "burst: 20 ms later, same burst");
  check(!b.pausedBefore(1520, 500), "burst: exactly the gap, same burst");
  check(b.pausedBefore(2021, 500), "burst: past the gap, new burst");
  check(!b.pausedBefore(2041, 500), "burst: then the same burst again");
  b.reset();
  check(!b.pausedBefore(90000, 500), "burst: after reset, no pause");

  // --- Opus RTP time --------------------------------------------------------
  const int S = 1920; // 40 ms at 48 kHz, as the camera sends
  check(burbu::opusRtpTime(1000 + S, 1000, S) == 1000 + S, "time: exact step");
  check(burbu::opusRtpTime(1000 + S + 8, 1000, S) == 1000 + S + 2,
        "time: capture 8 late, followed by 2");
  check(burbu::opusRtpTime(1000 + S - 8, 1000, S) == 1000 + S - 2,
        "time: capture 8 early, followed by 2");
  check(burbu::opusRtpTime(1000 + 961, 1000, S) == 1000 + S - 2,
        "time: half-frame jump ignored");
  check(burbu::opusRtpTime(1000 + 2 * S, 1000, S) == 1000 + 2 * S,
        "time: a whole lost frame kept as a gap");
  check(burbu::opusRtpTime(1000 + 10 * S, 1000, S) == 1000 + 10 * S,
        "time: long gap kept");
  check(burbu::opusRtpTime(1000, 1000, S) == 1000,
        "time: capture a whole frame behind kept");
  check(burbu::opusRtpTime(1234, 1000, 0) == 1234,
        "time: unknown packet length keeps capture time");
  check(burbu::opusRtpTime(0xFFFFFF00u + S, 0xFFFFFF00u, S) ==
            uint32_t(0xFFFFFF00u + S),
        "time: across the 32-bit wrap");

  // The jump measured on the ventana camera (11-12, deltas 961, 2880, 961)
  // amid normal jitter: every step stays 1920 +- 2 and the stream ends
  // where the capture clock says.
  {
    int deltas[] = {1922, 1921, 1919, 961, 2880, 961, 2879, 1920, 1918, 1924};
    uint32_t cap = 5000, out = 5000;
    bool steady = true;
    for (int d : deltas) {
      cap += d;
      uint32_t n = burbu::opusRtpTime(cap, out, S);
      int step = int(n - out);
      if (step < S - 2 || step > S + 2) steady = false;
      out = n;
    }
    int drift = int(cap - out);
    check(steady && drift >= -4 && drift <= 4,
          "time: measured jump smoothed, ends on the capture clock");
  }
  // Clock drift of -123 ppm (as measured) and +500 ppm, 10 minutes: steps
  // stay 1920 +- 2 and audio never strays a frame from the capture clock.
  for (double ppm : {-123.0, 500.0}) {
    uint32_t out = 0;
    double cap = 0;
    bool steady = true, close = true;
    for (int i = 0; i < 15000; i++) {
      cap += S * (1 + ppm / 1e6) + ((i * 7919) % 17 - 8); // jitter +-8
      uint32_t n = burbu::opusRtpTime(uint32_t(int64_t(cap)), out, S);
      int step = int(n - out);
      if (step < S - 2 || step > S + 2) steady = false;
      if (std::abs(int(int64_t(cap) - int64_t(n))) > S / 4) close = false;
      out = n;
    }
    char name[96];
    std::snprintf(name, sizeof name,
                  "time: %+.0f ppm for 10 min, steady and within 10 ms", ppm);
    check(steady && close, name);
  }

  return fails ? 1 : 0;
}
EOF

"$CXX" -std=c++17 -Wall -Wextra -Werror -o "$BASE/banco" "$BASE/banco.cpp" -I"$BASE" || { echo "FAIL compile"; exit 1; }
"$BASE/banco"
