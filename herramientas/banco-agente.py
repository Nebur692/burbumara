#!/usr/bin/env python3
"""Drives burbumara-agente the way Home Assistant does (see banco-agente.sh).

    banco-agente.py <base>     (the roots banco-agente.sh built: en, es, placa)

Every check talks to the agent through aioesphomeapi, Home Assistant's own
library for the ESPHome native API, and looks at what the agent did in its
camera root (the settings file, the stand-ins' calls, the speaker's pipes).

BurbuMara (c) Nebur692 - GPL-2.0
"""
import asyncio
import base64
import logging
import os
import re
import socket
import subprocess
import sys
import threading
import time

from aioesphomeapi import (APIClient, LogLevel, MediaPlayerCommand, MediaPlayerState, UpdateCommand,
                            VoiceAssistantEventType, VoiceAssistantTimerEventType)
from aioesphomeapi.core import InvalidEncryptionKeyAPIError, RequiresEncryptionAPIError
from zeroconf import ServiceStateChange
from zeroconf.asyncio import AsyncServiceBrowser, AsyncServiceInfo, AsyncZeroconf

BASE = sys.argv[1]
logging.disable(logging.CRITICAL)        # aioesphomeapi tells of every retry
ZERO = base64.b64encode(bytes(32)).decode()
fails = 0


def check(name, ok):
    global fails
    print(f"{'OK  ' if ok else 'FAIL'}  {name}", flush=True)
    if not ok:
        fails += 1


def read(path):
    try:
        with open(path, encoding="utf-8") as f:
            return f.read()
    except OSError:
        return ""


async def until(cond, seconds=10):
    """A condition, never a fixed wait."""
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if cond():
            return True
        await asyncio.sleep(0.1)
    return cond()


class Camera:
    """A camera root: the agent, and prudynt's side of the speaker and the meter."""

    def __init__(self, name):
        self.name = name
        self.root = os.path.join(BASE, name)
        self.proc = None
        self.metrics = "prudynt_stream_fps{stream=\"0\"} 20\nburbumara_mic_level_dbfs -42.4\nburbumara_speaker_active 0\n"
        for fifo in ("play", "playctl"):
            p = self.path(fifo)
            if not os.path.exists(p):
                os.mkfifo(p)
            threading.Thread(target=self._pipe, args=(p,), daemon=True).start()
        threading.Thread(target=self._meter, daemon=True).start()
        self.ding_echo = True                     # the microphone hears the wake sound
        threading.Thread(target=self._tap, daemon=True).start()

    def path(self, *p):
        return os.path.join(self.root, *p)

    def _pipe(self, path):
        # Held open read-write, so a reader is always there, like prudynt's.
        fd = os.open(path, os.O_RDWR)
        buf = b""
        while True:
            buf += os.read(fd, 65536)
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                with open(self.path("played"), "a", encoding="utf-8") as f:
                    f.write(line.decode("utf-8", "replace") + "\n")

    def _meter(self):
        s = socket.socket(socket.AF_UNIX)
        s.bind(self.path("prudynt.sock"))
        s.listen(4)
        while True:
            c, _ = s.accept()
            c.recv(64)
            c.sendall(self.metrics.encode())
            c.close()

    def _tap(self):
        # prudynt's PCM tap: a FIFO it writes 20 ms of 16 kHz audio into
        # while someone reads it, and drops otherwise.
        path = self.path("audio_mic.pcm")
        if not os.path.exists(path):
            os.mkfifo(path)
        frame = b"\x10\x00\xf0\xff" * 160
        loud = b"\x00\x40\x00\xc0" * 160            # the ding, as loud as on the altillo
        dings, left = 0, 0
        fd = -1
        while True:
            # Once the ding is asked for, the microphone hears it for 160 ms.
            n = sum("ding.wav" in l for l in self.played())
            if n > dings:
                dings, left = n, (8 if self.ding_echo else 0)
            if fd < 0:
                try:
                    fd = os.open(path, os.O_WRONLY | os.O_NONBLOCK)
                except OSError:
                    time.sleep(0.02)
                    continue
            try:
                os.write(fd, loud if left else frame)
                left = max(0, left - 1)
            except BlockingIOError:
                pass
            except OSError:
                os.close(fd)
                fd = -1
            time.sleep(0.02)

    def played(self):
        return read(self.path("played")).splitlines()

    def calls(self):
        return read(self.path("calls")).splitlines()

    def conf(self):
        return read(self.path("etc", "burbumara.conf"))

    def start(self):
        self.proc = subprocess.Popen([self.path("agente")], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def stop(self, kill=False):
        if self.proc:
            (self.proc.kill if kill else self.proc.terminate)()
            self.proc.wait()
            self.proc = None


class HA:
    """One Home Assistant connection: entities by object id, live states."""

    def __init__(self):
        self.c = None
        self.info = None
        self.ents = {}
        self.states = {}
        self.logs = []

    async def connect(self, psk=None, logs=False):
        last = None
        for _ in range(50):
            try:
                self.c = APIClient("127.0.0.1", 6053, None, noise_psk=psk, client_info="banco")
                await self.c.connect(login=True)
                break
            except (RequiresEncryptionAPIError, InvalidEncryptionKeyAPIError):
                raise
            except Exception as e:  # not listening yet
                last = e
                await asyncio.sleep(0.1)
        else:
            raise last
        self.info = await self.c.device_info()
        ents, _ = await self.c.list_entities_services()
        self.ents = {e.object_id: e for e in ents}
        self.states = {}
        self.c.subscribe_states(lambda s: self.states.__setitem__(s.key, s))
        if logs:
            self.c.subscribe_logs(lambda m: self.logs.append(m.message.decode("utf-8", "replace")), log_level=LogLevel.LOG_LEVEL_VERY_VERBOSE)
        await until(lambda: len(self.states) >= sum(1 for e in ents if type(e).__name__ != "ButtonInfo" and e.object_id != "root_pass"), 5)
        return self

    async def close(self):
        try:
            await self.c.disconnect()
        except Exception:
            pass

    def key(self, obj):
        return self.ents[obj].key

    def st(self, obj):
        s = self.states.get(self.key(obj))
        return None if s is None or getattr(s, "missing_state", False) else s.state

    def full(self, obj):
        return self.states.get(self.key(obj))


async def main():
    en = Camera("en")
    es_ = Camera("es")
    placa = Camera("placa")

    # 1. Announcement: what Home Assistant sees when it adds the camera.
    en.start()
    ha = await HA().connect()
    i = ha.info
    check("device: name and friendly name", i.name == "burbumara-en" and i.friendly_name == "BurbuMara en")
    check("device: model, maker, versions", i.model == "Test camera (T31N)" and i.manufacturer == "BurbuMara"
          and i.project_name == "BurbuMara.Test camera (T31N)" and i.project_version == "0.1.0" and i.esphome_version)
    check("device: encryption offered, no key yet", i.api_encryption_supported and i.api_encryption_provisionable)
    # API 1.15 on, Home Assistant asks for the capabilities and waits for them
    # (found against a real Home Assistant 2026.12.2: a timeout every 10 s).
    caps = await asyncio.wait_for(ha.c.device_capabilities(), 5)
    check("device: capabilities answered (voice: satellite)", caps.voice_assistant.feature_flags == 61)
    kinds = {}
    for e in ha.ents.values():
        kinds[type(e).__name__] = kinds.get(type(e).__name__, 0) + 1
    # 14 settings less 2 this board lacks (IR level, status LED) and 2 the
    # media player stands for (speaker switch, speaker volume), and 16 more.
    check(f"entities: 33 ({len(ha.ents)})", len(ha.ents) == 33)
    check("entities: no IR level, no LED here", "ir_level" not in ha.ents and "status_led" not in ha.ents)
    check("entities: speaker is a media player", type(ha.ents["media_speaker"]).__name__ == "MediaPlayerInfo"
          and "speaker" not in ha.ents and "spk_vol" not in ha.ents and "play" not in ha.ents)
    mp = ha.ents["media_speaker"]
    # prudynt streams a URL, and of what it streams these images build Opus
    # alone: MP3 was refused on both cameras (18-12-2026).
    check("media player: Ogg Opus 48 kHz mono, announce", [(f.format, f.sample_rate, f.num_channels) for f in mp.supported_formats]
          == [("opus", 48000, 1), ("opus", 48000, 1)] and mp.feature_flags & 1048576 and mp.feature_flags & 512)
    check("entities: English names", ha.ents["camera"].name == "Camera" and ha.ents["daynight"].name == "Day/night")
    rp = ha.ents["root_pass"]
    check("root box: a password text, no state", type(rp).__name__ == "TextInfo" and rp.mode == 1 and rp.min_length == 8
          and ha.full("root_pass") is not None and ha.full("root_pass").missing_state)
    check("categories: camera main, flip config, wifi diagnostic", ha.ents["camera"].entity_category == 0
          and ha.ents["flip"].entity_category == 1 and ha.ents["wifi"].entity_category == 2)
    check("keys: all different", len({e.key for e in ha.ents.values()}) == len(ha.ents))

    # 2. State, from the real burbumara-conf and the image's prudynt.json.
    check("state: camera ON", ha.st("camera") is True)
    check("state: day/night Auto", ha.st("daynight") == "Auto")
    check("state: codec H.265, 640x360", ha.st("codec") == "H.265" and ha.st("detect") == "640x360")
    check("state: mic volume 80", ha.st("mic_vol") == 80)
    check("sensors: memory without MemAvailable 18.0", abs((ha.st("memory") or 0) - 18.0) < 0.01)
    check("sensors: mode Day, no microSD", ha.st("mode") == "Day" and ha.st("sd_card") is False)
    check("sensors: frame rates 20/0, sound -42 dBFS", ha.st("fps_main") == 20 and ha.st("fps_detect") == 0 and ha.st("sound_level") == -42)
    check("sensors: last boot is a timestamp", ha.ents["last_boot"].device_class == "timestamp")
    check("update: offers 0.2.0 over 0.1.0", await until(lambda: ha.full("firmware") is not None and ha.full("firmware").latest_version == "0.2.0")
          and ha.full("firmware").current_version == "0.1.0" and not ha.full("firmware").release_summary)
    # WiFi: "lo" is no WiFi to nl80211, so the wireless extensions are what is left.
    check("wifi: none from a percentage", ha.st("wifi") is None and
          subprocess.run([en.path("agente"), "--wifi"], capture_output=True, text=True).stdout.strip() == "unknown")
    with open(en.path("wireless"), "w") as f:
        f.write("Inter-| sta-|   Quality        |\n face | tus | link level noise |\n    lo: 0000   80.  -56.    0.       0      0\n")

    # 3. Commands, as Home Assistant sends them.
    ha.c.number_command(ha.key("mic_vol"), 55.0)
    check("number: mic volume 55", await until(lambda: ha.st("mic_vol") == 55))
    check("number: kept in prudynt.user", '"mic_vol": 55' in read(en.path("etc", "prudynt.user.json")).replace(":55", ": 55"))
    ha.c.number_command(ha.key("mic_vol"), 500.0)
    ha.c.number_command(ha.key("mic_vol"), float("nan"))
    await asyncio.sleep(1)
    check("number: out of range and NaN ignored", ha.st("mic_vol") == 55)
    ha.c.select_command(ha.key("daynight"), "Night")
    check("select: night", await until(lambda: ha.st("daynight") == "Night"))
    check("select: daynight forced", "daynight night" in en.calls())
    ha.c.select_command(ha.key("daynight"), "Foo")
    await asyncio.sleep(1)
    check("select: unknown option ignored", ha.st("daynight") == "Night")
    ha.c.switch_command(ha.key("flip"), True)
    check("switch: flip ON", await until(lambda: ha.st("flip") is True))
    ha.c.switch_command(0x12345678, True)
    await asyncio.sleep(1)
    ha.c.switch_command(ha.key("flip"), False)
    check("unknown key ignored, still answering", await until(lambda: ha.st("flip") is False))
    ha.c.switch_command(ha.key("flip"), True)
    await until(lambda: ha.st("flip") is True)

    # 3b. Access: IPv6 and the root password (by stdin, never sent back).
    check("state: IPv6 OFF by default", ha.st("ipv6") is False)
    ha.c.switch_command(ha.key("ipv6"), True)
    check("switch: IPv6 ON", await until(lambda: ha.st("ipv6") is True))
    ha.c.switch_command(ha.key("ipv6"), False)
    check("switch: IPv6 OFF again", await until(lambda: ha.st("ipv6") is False))
    ha.c.text_command(ha.key("root_pass"), "Desde.HA-123")
    check("root pass: set from HA", await until(lambda: read(en.path("etc", "shadow")).strip() == "root:Desde.HA-123"))
    ha.c.text_command(ha.key("root_pass"), "corta")
    ha.c.text_command(ha.key("root_pass"), "con espacios dentro")
    await asyncio.sleep(1)
    check("root pass: bad ones refused", read(en.path("etc", "shadow")).strip() == "root:Desde.HA-123")
    check("root pass: never sent back", all("Desde.HA" not in str(s) for s in ha.states.values()))

    # 3c. The speaker: a media player, and the chime.
    url = "https://ha.local/api/esphome/ffmpeg_proxy/abc/def.mp3"
    ha.c.media_player_command(ha.key("media_speaker"), media_url=url)
    check("media: URL to the player", await until(lambda: f"PLAY url={url}" in en.played(), 5))
    check("media: playing", await until(lambda: ha.st("media_speaker") == MediaPlayerState.PLAYING, 5))
    en.metrics = en.metrics.replace("speaker_active 0", "speaker_active 1")
    check("talk: ON while audible", await until(lambda: ha.st("talk") is True, 8))
    en.metrics = en.metrics.replace("speaker_active 1", "speaker_active 0")
    check("media: idle once quiet", await until(lambda: ha.st("media_speaker") == MediaPlayerState.IDLE, 8))
    check("talk: OFF again", ha.st("talk") is False)
    long_url = "https://ha.local/api/media?authSig=" + "x" * 1500
    ha.c.media_player_command(ha.key("media_speaker"), media_url=long_url, announcement=True)
    # Told as playing: Home Assistant 2026.12.2 drops a state of ANNOUNCING.
    check("media: 1.5 KB URL, an announcement told as playing", await until(lambda: f"PLAY url={long_url}" in en.played(), 5)
          and await until(lambda: ha.st("media_speaker") == MediaPlayerState.PLAYING, 5))
    n = len(en.played())
    for bad in ("http://ha.local/a.mp3 vol=100", "ftp://ha.local/a.mp3", "http://ha.local/a.mp3\nSTOP",
                "https://ha.local/" + "y" * 2100):
        ha.c.media_player_command(ha.key("media_speaker"), media_url=bad)
    await asyncio.sleep(1)
    check("media: spaces, newlines, non-http, too long ignored", len(en.played()) == n)
    ha.c.media_player_command(ha.key("media_speaker"), command=MediaPlayerCommand.STOP)
    check("media: stop to the control pipe", await until(lambda: "STOP" in en.played(), 5)
          and await until(lambda: ha.st("media_speaker") == MediaPlayerState.IDLE, 5))
    # 0.8, not the factory 60 (0.6): a check already true before the command
    # would measure nothing.
    ha.c.media_player_command(ha.key("media_speaker"), volume=0.8)
    check("media: volume 0.8 = SPK_VOL 90", await until(lambda: re.search(r'"spk_vol":\s*90\b', read(en.path("etc", "prudynt.user.json"))))
          and await until(lambda: abs((ha.full("media_speaker").volume or 0) - 0.8) < 0.01))
    ha.c.media_player_command(ha.key("media_speaker"), command=MediaPlayerCommand.MUTE)
    check("media: mute = speaker off", await until(lambda: ha.full("media_speaker").muted is True))
    ha.c.media_player_command(ha.key("media_speaker"), command=MediaPlayerCommand.UNMUTE)
    check("media: unmute", await until(lambda: ha.full("media_speaker").muted is False))
    ha.c.button_command(ha.key("chime"))
    check("chime: the chime file", await until(lambda: f"PLAY path={en.path('timbre.wav')}" in en.played(), 5))

    # 4. The Camera switch: standby.
    open(en.path("calls"), "w").close()
    # The real init script leaves prudynt running with the agent's pipe as
    # its stdout (seen 12-12-2026: the agent hung reading it): so does this one.
    with open(en.path("etc", "init.d", "S31prudynt"), "w") as f:
        f.write('#!/bin/sh\necho "S31prudynt $*" >>"$ROOT/calls"\n[ "$1" = start ] && { sleep 600 & }\nexit 0\n')
    ha.c.switch_command(ha.key("camera"), False)
    check("camera OFF: state", await until(lambda: ha.st("camera") is False))
    check("camera OFF: video stopped", "S31prudynt stop" in en.calls() and os.path.exists(en.path("run", "burbumara", "standby")))
    check("camera OFF: mode Standby, media off", await until(lambda: ha.st("mode") == "Standby")
          and await until(lambda: ha.st("media_speaker") == MediaPlayerState.OFF))
    check("camera OFF: no frame rates", ha.st("fps_main") is None and ha.st("sound_level") is None)
    n = len(en.played())
    ha.c.button_command(ha.key("chime"))
    await asyncio.sleep(1)
    check("camera OFF: speaker ignored", len(en.played()) == n)
    ha.c.switch_command(ha.key("camera"), True)
    check("camera ON: video started", await until(lambda: "S31prudynt start" in en.calls())
          and not os.path.exists(en.path("run", "burbumara", "standby")))
    check("camera ON: state, daemon left running", await until(lambda: ha.st("camera") is True))
    ha.c.switch_command(ha.key("camera"), False)
    check("camera ON: agent still answers", await until(lambda: ha.st("camera") is False))
    ha.c.switch_command(ha.key("camera"), True)
    check("camera ON: and back on", await until(lambda: ha.st("camera") is True))
    check("wifi: -56 dBm from the wireless extensions", await until(lambda: ha.st("wifi") == -56, 70)
          and subprocess.run([en.path("agente"), "--wifi"], capture_output=True, text=True).stdout.strip() == "-56 dBm")

    # 5. Firmware update and restart.
    ha.c.update_command(ha.key("firmware"), UpdateCommand.INSTALL)
    check("update: installer told the version", await until(lambda: "ota install https://rel.test/v0.2.0" in en.calls(), 5))
    check("update: in progress shown", await until(lambda: ha.full("firmware").in_progress is True, 5))
    ha.c.button_command(ha.key("restart"))
    ha.c.number_command(ha.key("mic_vol"), 33.0)
    check("update: restart and settings ignored meanwhile", await until(lambda: ha.full("firmware").in_progress is False)
          and "reboot" not in en.calls() and ha.st("mic_vol") == 55)
    check("update: failure shown with code", await until(lambda: re.search("damaged.*042-001-141-065", ha.full("firmware").release_summary or "")))
    with open(en.path("latest.json"), "w") as f:
        f.write('{"tag_name": "v0.3.0", "name": "BurbuMara 0.3.0"}')
    ha.c.update_command(ha.key("firmware"), UpdateCommand.CHECK)
    check("check: new latest at once", await until(lambda: ha.full("firmware").latest_version == "0.3.0"))
    with open(en.path("latest.json"), "w") as f:
        f.write('{"tag_name": "v0.4.0", "name": "BurbuMara 0.4.0"}')
    ha.c.button_command(ha.key("check_update"))
    await asyncio.sleep(2)
    check("check: once a minute", ha.full("firmware").latest_version == "0.3.0")
    check("test versions: OFF by default", ha.st("test_versions") is False)
    ha.c.switch_command(ha.key("test_versions"), True)
    check("test versions ON: kept", await until(lambda: ha.st("test_versions") is True) and "TEST_VERSIONS=on" in en.conf())
    check("test versions ON: offers 0.5.0", await until(lambda: ha.full("firmware").latest_version == "0.5.0")
          and ha.full("firmware").release_url.endswith("/releases/tag/v0.5.0"))
    ha.c.switch_command(ha.key("test_versions"), False)
    check("test versions OFF: stable again", await until(lambda: ha.full("firmware").latest_version == "0.4.0"))

    # 5b. The voice assistant: an Assist satellite, as Home Assistant runs it.
    check("voice: satellite features", ha.info.voice_assistant_feature_flags == 61)
    cfg = await ha.c.get_voice_assistant_configuration(5)
    check("voice: no wake word on the camera itself", cfg.max_active_wake_words == 0 and not cfg.available_wake_words)
    runs, audio, stops, run_times, noise_levels, finished, silent = [], [], [], [], [], [], []
    end_on_stop = False

    async def on_start(conversation_id, flags, audio_settings, wake_word_phrase):
        runs.append((conversation_id, flags))
        noise_levels.append(audio_settings.noise_suppression_level)
        run_times.append(time.monotonic())
        return 0                                  # 0: the audio comes over the API

    async def on_audio(data, data2=b""):         # Home Assistant's handler takes a second channel
        audio.append(len(data))
        silent.append((time.monotonic(), not any(data)))

    async def on_stop(abort):
        stops.append(abort)
        # Home Assistant ends a run the device stops with that run's RUN_END,
        # which arrives after the device has asked for its next run.
        if end_on_stop:
            ha.c.send_voice_assistant_event(VoiceAssistantEventType.VOICE_ASSISTANT_RUN_END, {})

    async def on_finished(msg):                  # "announce finished", also after a spoken answer
        finished.append(msg.success)

    unsub = ha.c.subscribe_voice_assistant(handle_start=on_start, handle_stop=on_stop, handle_audio=on_audio,
                                           handle_announcement_finished=on_finished)
    await asyncio.sleep(0.5)
    check("voice: quiet until asked (wake word off)", not runs)
    ha.c.button_command(ha.key("assist"))
    check("voice: the button starts a run, no wake word", await until(lambda: runs, 5) and runs[-1][1] == 1)
    flows = await until(lambda: len(audio) >= 5, 5)
    check(f"voice: microphone audio flows, 1 KiB at a time ({audio[:8]})", flows and set(audio[:5]) == {1024})
    ev = VoiceAssistantEventType
    ha.c.send_voice_assistant_event(ev.VOICE_ASSISTANT_RUN_START, {})
    ha.c.send_voice_assistant_event(ev.VOICE_ASSISTANT_STT_VAD_END, {})
    await asyncio.sleep(0.5)
    n = len(audio)
    await asyncio.sleep(0.5)
    check("voice: speech ended, microphone stops", len(audio) == n)
    ha.c.send_voice_assistant_event(ev.VOICE_ASSISTANT_STT_END, {"text": "qué hora es"})
    ha.c.send_voice_assistant_event(ev.VOICE_ASSISTANT_INTENT_END, {"conversation_id": "conv-1", "continue_conversation": "0"})
    ha.c.send_voice_assistant_event(ev.VOICE_ASSISTANT_TTS_END, {"url": "http://ha.local/api/tts_proxy/hora.mp3"})
    ha.c.send_voice_assistant_event(ev.VOICE_ASSISTANT_RUN_END, {})
    check("voice: the answer plays", await until(lambda: "PLAY url=http://ha.local/api/tts_proxy/hora.mp3" in en.played(), 5))
    en.metrics = en.metrics.replace("speaker_active 0", "speaker_active 1")
    await asyncio.sleep(1.5)
    check("voice: the answer still plays, not finished yet", not finished)
    en.metrics = en.metrics.replace("speaker_active 1", "speaker_active 0")
    # Home Assistant's satellite stays "responding" until this arrives.
    check("voice: the answer has played, finished told", await until(lambda: finished == [True], 5))
    await asyncio.sleep(4)
    check("voice: no new run after a plain answer", len(runs) == 1)
    ha.c.button_command(ha.key("assist"))
    check("voice: the conversation goes on (its id)", await until(lambda: len(runs) == 2, 5) and runs[-1][0] == "conv-1")
    ha.c.send_voice_assistant_event(ev.VOICE_ASSISTANT_STT_VAD_END, {})
    ha.c.send_voice_assistant_event(ev.VOICE_ASSISTANT_INTENT_END, {"conversation_id": "conv-1", "continue_conversation": "1"})
    ha.c.send_voice_assistant_event(ev.VOICE_ASSISTANT_TTS_END, {"url": "http://ha.local/api/tts_proxy/que.mp3"})
    ha.c.send_voice_assistant_event(ev.VOICE_ASSISTANT_RUN_END, {})
    check("voice: a question back is played", await until(lambda: "PLAY url=http://ha.local/api/tts_proxy/que.mp3" in en.played(), 5))
    check("voice: ... and it listens again", await until(lambda: len(runs) == 3, 30) and runs[-1][1] == 1)
    check("voice: ... after telling the question back finished", len(finished) == 2)
    ha.c.send_voice_assistant_event(ev.VOICE_ASSISTANT_RUN_END, {})
    await asyncio.sleep(1.5)
    check("voice: a run with no spoken answer tells nothing", len(finished) == 2)
    # The wake word: Home Assistant listens; without an engine it says so.
    ha.c.switch_command(ha.key("wake_word"), True)
    check("voice: wake word switch on", await until(lambda: ha.st("wake_word") is True) and "VOICE_WAKE=on" in en.conf())
    check("voice: listens for the wake word", await until(lambda: len(runs) == 4, 10) and runs[-1][1] == 3)
    ha.c.send_voice_assistant_event(ev.VOICE_ASSISTANT_ERROR, {"code": "wake-engine-missing", "message": "no engine"})
    await asyncio.sleep(4)
    check("voice: no wake word engine, no loop", len(runs) == 4)
    ha.c.switch_command(ha.key("wake_word"), False)
    await until(lambda: ha.st("wake_word") is False)
    # Announcements: the chime first, then the message, then "done".
    n = len(en.played())
    task = asyncio.ensure_future(ha.c.send_voice_assistant_announcement_await_response(
        "http://ha.local/api/tts_proxy/aviso.mp3", 30, text="Hay alguien en la puerta",
        preannounce_media_id="http://ha.local/static/ding.mp3", start_conversation=True))
    check("announce: the chime plays first", await until(lambda: "PLAY url=http://ha.local/static/ding.mp3" in en.played()[n:], 5)
          and "PLAY url=http://ha.local/api/tts_proxy/aviso.mp3" not in en.played()[n:])
    await asyncio.sleep(1)
    en.metrics = en.metrics.replace("speaker_active 0", "speaker_active 1")
    await asyncio.sleep(1.5)
    en.metrics = en.metrics.replace("speaker_active 1", "speaker_active 0")
    check("announce: then the message", await until(lambda: "PLAY url=http://ha.local/api/tts_proxy/aviso.mp3" in en.played()[n:], 8))
    en.metrics = en.metrics.replace("speaker_active 0", "speaker_active 1")
    await asyncio.sleep(1.5)
    en.metrics = en.metrics.replace("speaker_active 1", "speaker_active 0")
    done = await asyncio.wait_for(task, 15)
    check("announce: finished, told", done.success is True)
    check("announce: it asked, so it listens", await until(lambda: len(runs) == 5, 10) and runs[-1][1] == 1)
    ha.c.send_voice_assistant_event(ev.VOICE_ASSISTANT_RUN_END, {})
    # Timers: the chime when one ends.
    n = len(en.played())
    ha.c.send_voice_assistant_timer_event(VoiceAssistantTimerEventType.VOICE_ASSISTANT_TIMER_FINISHED, "t1", "pasta", 600, 0, False)
    check("timer: finished, the chime", await until(lambda: any("timbre.wav" in l for l in en.played()[n:]), 5))
    # Standby: it stops listening and does not start.
    n_audio = len(audio)
    ha.c.button_command(ha.key("assist"))
    # Listening for real (audio flowing) before the camera goes to standby.
    listening = await until(lambda: len(runs) == 6, 5) and await until(lambda: len(audio) > n_audio + 3, 5)
    ha.c.switch_command(ha.key("camera"), False)
    standby = await until(lambda: ha.st("mode") == "Standby", 10)
    await asyncio.sleep(1.5)
    n = len(audio)
    await asyncio.sleep(1)
    check(f"voice: standby ends the run (listening {listening}, standby {standby}, audio after {len(audio) - n})",
          listening and standby and len(audio) == n)
    ha.c.button_command(ha.key("assist"))
    await asyncio.sleep(2)
    check(f"voice: standby, the button does nothing ({len(runs)} runs: {runs[5:]})", len(runs) == 6)
    ha.c.switch_command(ha.key("camera"), True)
    await until(lambda: ha.st("camera") is True)
    # Home Assistant's wake word service restarting ends every run at once
    # (seen 18-12-2026: eleven runs in two seconds): the camera waits more
    # each time instead of asking again in a loop.
    n0 = len(runs)
    voz_log = []
    ha.c.subscribe_logs(lambda m: voz_log.append(m.message.decode("utf-8", "replace")), log_level=LogLevel.LOG_LEVEL_VERY_VERBOSE)
    ha.c.switch_command(ha.key("wake_word"), True)
    # The speaker may still count as busy (the timer's chime: this stand-in
    # never reports it audible, so the agent waits its 20 s): the 8 s are
    # counted from the first run.
    await until(lambda: len(runs) > n0, 30)
    seen = n0
    t0 = run_times[n0] if len(run_times) > n0 else time.monotonic()
    while time.monotonic() - t0 < 8:
        if len(runs) > seen:
            seen = len(runs)
            ha.c.send_voice_assistant_event(ev.VOICE_ASSISTANT_RUN_END, {})
        await asyncio.sleep(0.05)
    quick = len(runs) - n0
    gaps = [round(b - a, 1) for a, b in zip(run_times[n0:], run_times[n0 + 1:])]
    # Waits of 1, 2, 4 s: runs at about 0, 1, 3 and 7 s.
    check(f"voice: runs ended at once, it waits 1, 2, 4 s ({quick} runs in 8 s, gaps {gaps})", 3 <= quick <= 4)
    if not 3 <= quick <= 4:
        print("      " + "\n      ".join(l for l in voz_log if "voz" in l)[-1500:])
    # The "Ask" button while listening for the wake word (seen 18-12-2026:
    # the old run's end came after the new run had started and ended it,
    # eight runs in three seconds). Its end must not touch the new run.
    await asyncio.sleep(6)                      # the waits above are over
    n0 = len(runs)
    ha.c.send_voice_assistant_event(ev.VOICE_ASSISTANT_RUN_START, {})
    await asyncio.sleep(0.3)
    end_on_stop = True
    ha.c.button_command(ha.key("assist"))
    await asyncio.sleep(4)
    end_on_stop = False
    new = runs[n0:]
    check(f"voice: Ask while listening for the wake word, one run that stays ({new})", len(new) == 1 and new[0][1] == 1)
    ha.c.send_voice_assistant_event(ev.VOICE_ASSISTANT_RUN_END, {})
    # Home Assistant's noise suppression, as the user sets it: it goes with
    # every request (speex, before the wake word and speech to text).
    vn = ha.ents["voice_ns"]
    check("voice: noise reduction select, off by default", list(vn.options) == ["Off", "Low", "Medium", "High", "Very high"]
          and ha.st("voice_ns") == "Off" and noise_levels and noise_levels[-1] == 0)
    # A new level reaches the run already listening for the wake word at once
    # (18-12-2026: the rack kept its level-0 run until the next restart).
    n0 = len(runs)
    ha.c.select_command(ha.key("voice_ns"), "High")
    await until(lambda: ha.st("voice_ns") == "High")
    check("voice: High restarts the wake word run, level 3", await until(lambda: len(runs) > n0, 10) and noise_levels[-1] == 3
          and runs[-1][1] == 3 and "VOICE_NS=3" in en.conf())
    await asyncio.sleep(5)
    n0 = len(runs)
    ha.c.button_command(ha.key("assist"))
    check("voice: a run from the button asks level 3 too", await until(lambda: len(runs) > n0, 10) and noise_levels[-1] == 3)
    ha.c.send_voice_assistant_event(ev.VOICE_ASSISTANT_RUN_END, {})
    # Right after boot prudynt's tap is not there yet: no run is asked for
    # until it is (on the rack, 18-12-2026: two runs failed first).
    os.unlink(en.path("audio_mic.pcm"))
    await asyncio.sleep(6)
    n0 = len(runs)
    ha.c.button_command(ha.key("assist"))
    await asyncio.sleep(3)
    check("voice: no microphone tap, no run asked", len(runs) == n0)
    os.mkfifo(en.path("audio_mic.pcm"))
    ha.c.button_command(ha.key("assist"))
    check("voice: the tap back, a run again", await until(lambda: len(runs) > n0, 10))
    ha.c.send_voice_assistant_event(ev.VOICE_ASSISTANT_RUN_END, {})
    ha.c.select_command(ha.key("voice_ns"), "Off")
    await until(lambda: ha.st("voice_ns") == "Off")
    ha.c.switch_command(ha.key("wake_word"), False)
    await until(lambda: ha.st("wake_word") is False)
    # The wake sound: off by default; on, a ding when the wake word is heard,
    # and silence to Home Assistant until the microphone has heard it die away.
    def mute_after(t, secs=2.0):
        got = [z for (s, z) in silent if s > t]
        zs = [s for (s, z) in silent if s > t and z]
        return got, (zs[-1] - zs[0] if zs else 0.0)
    ws = ha.ents["wake_sound"]
    check("wake sound: a switch, off by default", ha.st("wake_sound") is False and ws.entity_category == 1)
    await asyncio.sleep(5)
    n0, d0 = len(runs), len([l for l in en.played() if "ding.wav" in l])
    ha.c.button_command(ha.key("assist"))
    await until(lambda: len(runs) > n0, 10)
    t = time.monotonic()
    ha.c.send_voice_assistant_event(ev.VOICE_ASSISTANT_WAKE_WORD_END, {})
    await asyncio.sleep(2)
    got, _ = mute_after(t)
    check("wake sound off: no ding, the microphone goes on", len([l for l in en.played() if "ding.wav" in l]) == d0
          and len(got) > 20 and not any(z for z in got))
    ha.c.send_voice_assistant_event(ev.VOICE_ASSISTANT_RUN_END, {})
    ha.c.switch_command(ha.key("wake_sound"), True)
    check("wake sound: switch on", await until(lambda: ha.st("wake_sound") is True) and "WAKE_SOUND=on" in en.conf())
    for echo, name in ((True, "heard"), (False, "never heard")):
        en.ding_echo = echo
        await asyncio.sleep(5)
        n0 = len(runs)
        ha.c.button_command(ha.key("assist"))
        await until(lambda: len(runs) > n0, 10)
        await asyncio.sleep(0.5)
        t = time.monotonic()
        ha.c.send_voice_assistant_event(ev.VOICE_ASSISTANT_WAKE_WORD_END, {})
        await asyncio.sleep(2.5)
        got, span = mute_after(t)
        played = [l for l in en.played() if "ding.wav" in l]
        first = next((i for i, (s, z) in enumerate(silent) if s > t and z), None)
        back = first is not None and any(not z for (s, z) in silent[first:])
        ok = (0.15 <= span <= 0.8) if echo else (0.6 <= span <= 1.3)
        check(f"wake sound, {name}: the ding plays, silence {span:.2f} s, then the microphone", len(played) > d0
              and played[-1] == f"PLAY path={en.path('ding.wav')}" and ok and back)
        d0 = len(played)
        ha.c.send_voice_assistant_event(ev.VOICE_ASSISTANT_RUN_END, {})
        # The ding is heard playing and ends: the speaker is free again.
        en.metrics = en.metrics.replace("speaker_active 0", "speaker_active 1")
        await asyncio.sleep(1)
        en.metrics = en.metrics.replace("speaker_active 1", "speaker_active 0")
        await asyncio.sleep(3)
    en.ding_echo = True
    ha.c.switch_command(ha.key("wake_sound"), False)
    await until(lambda: ha.st("wake_sound") is False)
    # The pause after the wake word: a number in ms, 0 by default; set, that
    # long of silence after the wake word, then the microphone, no ding.
    wp = ha.ents["wake_pause"]
    check("wake pause: a number 0-2000 ms in steps of 100, 0 by default", (wp.min_value, wp.max_value, wp.step) == (0, 2000, 100)
          and wp.unit_of_measurement == "ms" and ha.st("wake_pause") == 0)
    ha.c.number_command(ha.key("wake_pause"), 600)
    check("wake pause: 600 kept", await until(lambda: ha.st("wake_pause") == 600) and "WAKE_PAUSE=600" in en.conf())
    await asyncio.sleep(1)
    n0, d0 = len(runs), len([l for l in en.played() if "ding.wav" in l])
    ha.c.button_command(ha.key("assist"))
    await until(lambda: len(runs) > n0, 10)
    await asyncio.sleep(0.5)
    t = time.monotonic()
    ha.c.send_voice_assistant_event(ev.VOICE_ASSISTANT_WAKE_WORD_END, {})
    await asyncio.sleep(2)
    got, span = mute_after(t)
    first = next((i for i, (s, z) in enumerate(silent) if s > t and z), None)
    back = first is not None and any(not z for (s, z) in silent[first:])
    check(f"wake pause 600 ms: silence {span:.2f} s, then the microphone, no ding", 0.4 <= span <= 0.8 and back
          and len([l for l in en.played() if "ding.wav" in l]) == d0)
    ha.c.send_voice_assistant_event(ev.VOICE_ASSISTANT_RUN_END, {})
    ha.c.number_command(ha.key("wake_pause"), 0)
    await until(lambda: ha.st("wake_pause") == 0)
    unsub()

    # 6. Logs: Home Assistant follows them.
    await ha.close()
    ha = await HA().connect(logs=True)
    ha.c.media_player_command(ha.key("media_speaker"), media_url="ftp://x")
    check("logs: a refused URL is told", await until(lambda: any("not an http(s) URL" in l for l in ha.logs), 5))

    # 7. The encryption key: Home Assistant hands it over (zero key), then
    # only that key gets in; the agent keeps it across a restart.
    await ha.close()
    ha = await HA().connect(psk=ZERO)
    key = base64.b64encode(os.urandom(32)).decode()
    ok = await ha.c.noise_encryption_set_key(key.encode())
    check("key: accepted over the zero key", ok is True)
    check("key: kept in burbumara.conf, 600", f"API_KEY={key}" in en.conf() and
          oct(os.stat(en.path("etc", "burbumara.conf")).st_mode & 0o777) == "0o600")
    check("key: never in the camera's log", key not in read(en.path("log")))
    await ha.close()
    ha = await HA().connect(psk=key)
    check("key: in with it, no longer provisionable", ha.info.api_encryption_provisionable is False)
    await ha.close()
    try:
        await HA().connect()
        check("key: plaintext refused", False)
    except RequiresEncryptionAPIError:
        check("key: plaintext refused (asks for the key)", True)
    try:
        await HA().connect(psk=base64.b64encode(os.urandom(32)).decode())
        check("key: a wrong key refused", False)
    except InvalidEncryptionKeyAPIError:
        check("key: a wrong key refused", True)
    en.stop()
    en.start()
    ha = await HA().connect(psk=key)
    check("key: still there after a restart", ha.info.name == "burbumara-en")
    ok = await ha.c.noise_encryption_set_key(b"")
    check("key: cleared", ok is True and "API_KEY" not in en.conf())
    await ha.close()
    ha = await HA().connect(psk=ZERO)
    check("key: provisionable again", ha.info.api_encryption_provisionable is True)

    # 8. mDNS: Home Assistant's zeroconf finds it, with an ESPHome's TXT.
    found = []
    az = AsyncZeroconf()
    AsyncServiceBrowser(az.zeroconf, "_esphomelib._tcp.local.",
                        handlers=[lambda zeroconf, service_type, name, state_change:
                                  found.append(name) if state_change is ServiceStateChange.Added else None])
    check("mdns: found", await until(lambda: "burbumara-en._esphomelib._tcp.local." in found, 10))
    info = AsyncServiceInfo("_esphomelib._tcp.local.", "burbumara-en._esphomelib._tcp.local.")
    await info.async_request(az.zeroconf, 3000)
    txt = {k.decode(): (v or b"").decode() for k, v in info.properties.items()}
    check("mdns: port 6053, address", info.port == 6053 and info.parsed_addresses())
    check("mdns: TXT of an ESPHome without a key", txt.get("friendly_name") == "BurbuMara en" and txt.get("mac") == "000000000000"
          and txt.get("api_encryption_supported") == "Noise_NNpsk0_25519_ChaChaPoly_SHA256" and txt.get("api_provisioning") == "zero-psk")
    await az.async_close()

    # 9. Restart from Home Assistant.
    ha.c.button_command(ha.key("restart"))
    check("restart: reboot asked", await until(lambda: "reboot" in en.calls(), 5))
    await ha.close()

    # 10. The agent dies: Home Assistant sees the connection go at once.
    en.stop()
    en.start()
    ha = await HA().connect()
    en.stop(kill=True)
    try:
        await asyncio.wait_for(ha.c.ping(), 5)
        check("agent gone: noticed", False)
    except Exception:
        check("agent gone: noticed", True)

    # 11. Spanish names; commands use the Spanish options.
    es_.start()
    ha = await HA().connect()
    check("es: names in Spanish", ha.ents["camera"].name == "Cámara" and ha.ents["media_speaker"].name == "Altavoz")
    check("es: friendly name, entity id stays", ha.info.friendly_name == "BurbuMara es")
    ha.c.select_command(ha.key("daynight"), "Noche")
    check("es: select by Spanish option", await until(lambda: ha.st("daynight") == "Noche"))
    check("es: last good update shown", ha.full("firmware").release_summary == "Última actualización: 0.1.0, el 2026-12-10.")
    with open(es_.path("ota.next"), "w") as f:
        f.write("2026-12-11T10:00:00Z error 042-001-141-999 something new\n")
    ha.c.update_command(ha.key("firmware"), UpdateCommand.INSTALL)
    check("es: unknown code shown as 000", await until(lambda: re.search("sin catalogar.*042-001-141-000", ha.full("firmware").release_summary or "")))
    rss = read(f"/proc/{es_.proc.pid}/status")
    m = re.search(r"VmRSS:\s+(\d+)", rss)
    print(f"      (agent resident memory here: {m.group(1) if m else '?'} kB)")
    await ha.close()
    es_.stop()

    # 12. A board with dimmable infrared LEDs and a status LED, and a microSD card.
    placa.start()
    ha = await HA().connect()
    check("placa: IR level and LED shown", "ir_level" in ha.ents and "status_led" in ha.ents
          and type(ha.ents["ir_level"]).__name__ == "NumberInfo")
    check("placa: IR level 100, LED OFF", ha.st("ir_level") == 100 and ha.st("status_led") is False)
    check("placa: microSD card in", ha.st("sd_card") is True)
    ha.c.number_command(ha.key("ir_level"), 40)
    check("placa: IR level 40", await until(lambda: ha.st("ir_level") == 40) and "IR_LEVEL=40" in placa.conf())
    ha.c.number_command(ha.key("ir_level"), 0)
    ha.c.number_command(ha.key("ir_level"), 101)
    await asyncio.sleep(1)
    check("placa: IR level out of range", ha.st("ir_level") == 40)
    ha.c.switch_command(ha.key("status_led"), True)
    check("placa: status LED ON", await until(lambda: ha.st("status_led") is True) and "STATUS_LED=on" in placa.conf())
    await ha.close()
    placa.stop()

    print("---")
    print("ALL OK" if fails == 0 else f"{fails} FAILED")
    return fails


if __name__ == "__main__":
    sys.exit(1 if asyncio.run(main()) else 0)
