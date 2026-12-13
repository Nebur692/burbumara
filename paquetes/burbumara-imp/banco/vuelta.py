#!/usr/bin/env python3
"""Two-way talk the way go2rtc (Frigate) does it: ONVIF backchannel over RTSP.

    vuelta.py rtsp://user:pass@host:port/ch0 tone.ulaw

DESCRIBE with "Require: www.onvif.org/ver20/backchannel", SETUP of the
sendonly PCMU track over TCP, PLAY, then the G.711 u-law file as RTP in
20 ms packets at real time. Digest authentication, as go2rtc uses it.
Prints what it sent; exits 1 on any RTSP error.
"""
import hashlib
import re
import socket
import struct
import sys
import time
from urllib.parse import urlsplit

REQUIRE = "Require: www.onvif.org/ver20/backchannel\r\n"


def md5(s):
    return hashlib.md5(s.encode()).hexdigest()


class Rtsp:
    def __init__(self, url):
        u = urlsplit(url)
        self.user, self.password = u.username, u.password
        self.url = f"rtsp://{u.hostname}:{u.port or 554}{u.path}"
        self.sock = socket.create_connection((u.hostname, u.port or 554), timeout=10)
        self.cseq = 0
        self.auth = None
        self.session = None
        self.buf = b""

    def _authorization(self, method, uri):
        if not self.auth:
            return ""
        realm, nonce = self.auth
        ha1 = md5(f"{self.user}:{realm}:{self.password}")
        ha2 = md5(f"{method}:{uri}")
        cnonce, nc = "0a4f113b", "00000001"
        resp = md5(f"{ha1}:{nonce}:{nc}:{cnonce}:auth:{ha2}")
        return (f'Authorization: Digest username="{self.user}", realm="{realm}", nonce="{nonce}", '
                f'uri="{uri}", qop=auth, nc={nc}, cnonce="{cnonce}", response="{resp}", algorithm=MD5\r\n')

    def _read_response(self):
        # interleaved RTP/RTCP the server sends between responses
        while True:
            while len(self.buf) < 4:
                d = self.sock.recv(4096)
                if not d:
                    raise SystemExit("vuelta: connection closed")
                self.buf += d
            if self.buf[:1] != b"$":
                break
            n = struct.unpack(">H", self.buf[2:4])[0]
            while len(self.buf) < 4 + n:
                self.buf += self.sock.recv(4096)
            self.buf = self.buf[4 + n:]
        while b"\r\n\r\n" not in self.buf:
            d = self.sock.recv(4096)
            if not d:
                raise SystemExit("vuelta: connection closed")
            self.buf += d
        head, self.buf = self.buf.split(b"\r\n\r\n", 1)
        head = head.decode(errors="replace")
        m = re.search(r"Content-Length:\s*(\d+)", head, re.I)
        n = int(m.group(1)) if m else 0
        while len(self.buf) < n:
            self.buf += self.sock.recv(4096)
        body, self.buf = self.buf[:n].decode(errors="replace"), self.buf[n:]
        status = int(head.split()[1])
        return status, head, body

    def request(self, method, uri, extra=""):
        for _ in range(2):
            self.cseq += 1
            msg = (f"{method} {uri} RTSP/1.0\r\nCSeq: {self.cseq}\r\nUser-Agent: banco-vuelta\r\n"
                   + (f"Session: {self.session}\r\n" if self.session else "")
                   + self._authorization(method, uri) + extra + "\r\n")
            self.sock.sendall(msg.encode())
            status, head, body = self._read_response()
            if status == 401 and not self.auth:
                m = re.search(r'Digest realm="([^"]*)", nonce="([^"]*)"', head)
                if not m:
                    raise SystemExit("vuelta: no Digest challenge")
                self.auth = (m.group(1), m.group(2))
                continue
            if status != 200:
                raise SystemExit(f"vuelta: {method} -> {status}")
            return head, body
        raise SystemExit(f"vuelta: {method} refused after authenticating")


def main():
    url, path = sys.argv[1], sys.argv[2]
    r = Rtsp(url)
    _, sdp = r.request("DESCRIBE", r.url, "Accept: application/sdp\r\n" + REQUIRE)
    # the backchannel is the sendonly audio section
    track = pt = None
    for section in sdp.split("m=")[1:]:
        if section.startswith("audio") and "a=sendonly" in section:
            for m in re.finditer(r"a=rtpmap:(\d+) PCMU/8000", section):
                pt = int(m.group(1))
            c = re.search(r"a=control:(\S+)", section)
            track = c.group(1) if c else None
    if track is None or pt is None:
        raise SystemExit("vuelta: no PCMU backchannel in the SDP")
    uri = track if track.startswith("rtsp://") else r.url.rstrip("/") + "/" + track
    head, _ = r.request("SETUP", uri, "Transport: RTP/AVP/TCP;unicast;interleaved=0-1\r\n" + REQUIRE)
    r.session = re.search(r"Session:\s*([^;\r\n]+)", head).group(1).strip()
    r.request("PLAY", r.url, "Range: npt=0.000-\r\n" + REQUIRE)

    data = open(path, "rb").read()
    seq, ts, ssrc = 1, 0, 0x42414E43
    start = time.monotonic()
    sent = 0
    for i in range(0, len(data), 160):
        payload = data[i:i + 160]
        rtp = struct.pack(">BBHII", 0x80, pt, seq & 0xFFFF, ts, ssrc) + payload
        r.sock.sendall(b"$" + bytes([0]) + struct.pack(">H", len(rtp)) + rtp)
        seq += 1
        ts += len(payload)
        sent += len(payload)
        # real time: one 20 ms packet every 20 ms
        delay = start + sent / 8000 - time.monotonic()
        if delay > 0:
            time.sleep(delay)
    time.sleep(1)
    r.request("TEARDOWN", r.url)
    print(f"vuelta: {sent} muestras PCMU enviadas (pt {pt}, pista {track})")


if __name__ == "__main__":
    main()
