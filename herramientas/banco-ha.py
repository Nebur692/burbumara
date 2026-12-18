#!/usr/bin/env python3
"""The camera added to a real Home Assistant, as a person would (banco-ha.sh).

    banco-ha.py <base>      HA_URL: the throw-away Home Assistant

Onboards the Home Assistant, waits for it to discover the camera by mDNS,
adds it through the ESPHome integration's own config flow (Home Assistant
hands the camera its encryption key), and checks the entity ids, a switch,
the media player and the Assist satellite through Home Assistant's API.

BurbuMara (c) Nebur692 - GPL-2.0
"""
import importlib.util
import json
import os
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("banco_agente", os.path.join(HERE, "banco-agente.py"))
ba = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ba)

HA = os.environ["HA_URL"]
CLIENT = HA + "/"
token = None
fails = 0


def check(name, ok):
    global fails
    print(f"{'OK  ' if ok else 'FAIL'}  {name}", flush=True)
    if not ok:
        fails += 1


def call(method, path, body=None, form=False, auth=True):
    data = None
    headers = {}
    if body is not None:
        if form:
            data = urllib.parse.urlencode(body).encode()
            headers["Content-Type"] = "application/x-www-form-urlencoded"
        else:
            data = json.dumps(body).encode()
            headers["Content-Type"] = "application/json"
    if auth and token:
        headers["Authorization"] = f"Bearer {token}"
    req = urllib.request.Request(HA + path, data=data, headers=headers, method=method)
    with urllib.request.urlopen(req, timeout=60) as r:
        t = r.read()
        return json.loads(t) if t else None


def until(cond, seconds):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        try:
            v = cond()
            if v:
                return v
        except (urllib.error.URLError, OSError, ValueError):
            pass
        time.sleep(1)
    return None


def ws(msg):
    """One call to Home Assistant's websocket API."""
    import asyncio
    import aiohttp

    async def ask():
        async with aiohttp.ClientSession() as s, s.ws_connect(HA + "/api/websocket") as w:
            await w.receive_json()
            await w.send_json({"type": "auth", "access_token": token})
            await w.receive_json()
            await w.send_json({"id": 1, **msg})
            return (await w.receive_json()).get("result")
    return asyncio.run(ask())


def flows_in_progress():
    """What the Integrations page lists as discovered (Home Assistant's
    websocket API: there is no REST call for it)."""
    import asyncio
    import aiohttp

    async def ask():
        async with aiohttp.ClientSession() as s, s.ws_connect(HA + "/api/websocket") as ws:
            await ws.receive_json()
            await ws.send_json({"type": "auth", "access_token": token})
            await ws.receive_json()
            await ws.send_json({"id": 1, "type": "config_entries/flow/progress"})
            return (await ws.receive_json()).get("result") or []
    return asyncio.run(ask())


def states():
    return {s["entity_id"]: s for s in call("GET", "/api/states")}


def main():
    global token

    cam = ba.Camera("es")
    cam.start()

    # Home Assistant up, then onboarded like a first start.
    check("ha: up", until(lambda: call("GET", "/api/onboarding", auth=False), 240) is not None)
    r = call("POST", "/api/onboarding/users", {"client_id": CLIENT, "name": "Banco", "username": "banco",
                                               "password": "banco-" + os.urandom(6).hex(), "language": "es"}, auth=False)
    t = call("POST", "/auth/token", {"grant_type": "authorization_code", "code": r["auth_code"], "client_id": CLIENT},
             form=True, auth=False)
    token = t["access_token"]
    call("POST", "/api/onboarding/core_config", {})
    call("POST", "/api/onboarding/analytics", {})
    call("POST", "/api/onboarding/integration", {"client_id": CLIENT, "redirect_uri": CLIENT + "?auth_callback=1"})
    check("ha: onboarded", token is not None)

    # Discovery: Home Assistant's zeroconf finds the camera on its own.
    def discovered():
        for f in flows_in_progress():
            if f.get("handler") == "esphome" and f.get("context", {}).get("source") == "zeroconf":
                return f
        return None
    flow = until(discovered, 90)
    check("ha: discovers the camera by mDNS", flow is not None)

    # Add it, the way the "Add" button does: the ESPHome integration's flow.
    if flow:
        step = call("POST", f"/api/config/config_entries/flow/{flow['flow_id']}", {})
    else:
        step = call("POST", "/api/config/config_entries/flow", {"handler": "esphome", "show_advanced_options": False})
        ip = os.popen("hostname -i").read().split()[0]
        step = call("POST", f"/api/config/config_entries/flow/{step['flow_id']}", {"host": ip, "port": 6053})
    seen = []
    for _ in range(6):
        seen.append(f"{step.get('type')}:{step.get('step_id', '')}")
        if step.get("type") != "form":
            break
        step = call("POST", f"/api/config/config_entries/flow/{step['flow_id']}", {})
    print(f"      (flow: {' -> '.join(seen)})")
    check("ha: entry created", step.get("type") == "create_entry")
    check("ha: gave the camera its key", until(lambda: "API_KEY=" in cam.conf(), 30) is not None)

    # The key takes effect on the reload that follows it (Home Assistant drops
    # the keyless session on purpose): wait for the whole device, not its first entity.
    want = ("switch.burbumara_es_camara", "media_player.burbumara_es_altavoz", "update.burbumara_es_firmware",
            "sensor.burbumara_es_senal_wifi")

    def complete():
        x = states()
        ok = all(x.get(e, {}).get("state") not in (None, "unavailable") for e in want) and \
            any(e.startswith("assist_satellite.burbumara_es") and x[e]["state"] != "unavailable" for e in x)
        return x if ok else None
    s = until(complete, 120) or states()
    mine = sorted(e for e in s if "burbumara_es" in e)
    print("      (entities: " + ", ".join(mine) + ")")
    check("entity ids: switch.burbumara_es_camara, as with MQTT", "switch.burbumara_es_camara" in s)
    check("entity ids: media player, satellite, firmware",
          "media_player.burbumara_es_altavoz" in s and any(e.startswith("assist_satellite.burbumara_es") for e in s)
          and "update.burbumara_es_firmware" in s)
    # Home Assistant gives every voice satellite two assistant and two wake
    # word selects (VOICE_ASSISTANT_SELECT_COUNT): the "_2" ones are its own.
    check("satellite: Home Assistant's assistant and wake word selects",
          all(e in s for e in ("select.burbumara_es_assistant", "select.burbumara_es_assistant_2",
                               "select.burbumara_es_wake_word", "select.burbumara_es_wake_word_2")))
    check("states: camera on, wifi sensor there", s.get("switch.burbumara_es_camara", {}).get("state") == "on"
          and "sensor.burbumara_es_senal_wifi" in s)

    # A switch from Home Assistant reaches burbumara-conf.
    call("POST", "/api/services/switch/turn_off", {"entity_id": "switch.burbumara_es_camara"})
    check("service: camera off = standby", until(lambda: os.path.exists(cam.path("run", "burbumara", "standby")), 20) is not None
          and until(lambda: states()["switch.burbumara_es_camara"]["state"] == "off", 20) is not None)
    call("POST", "/api/services/switch/turn_on", {"entity_id": "switch.burbumara_es_camara"})
    until(lambda: states()["switch.burbumara_es_camara"]["state"] == "on", 20)

    # The media player: Home Assistant converts the sound for the camera
    # (its ffmpeg proxy) and hands it the URL.
    n = len(cam.played())
    call("POST", "/api/services/media_player/play_media",
         {"entity_id": "media_player.burbumara_es_altavoz", "media_content_id": HA + "/static/sounds/ding.mp3",
          "media_content_type": "music"})
    got = until(lambda: [l for l in cam.played()[n:] if l.startswith("PLAY url=")], 20)
    check("media: played through Home Assistant", bool(got))
    if got:
        # Converted for the camera: Home Assistant's ffmpeg proxy, to Ogg Opus.
        check("media: through Home Assistant's ffmpeg proxy, as Opus", "/api/esphome/ffmpeg_proxy/" in got[0] and got[0].endswith(".opus"))

    # The agent restarts: Home Assistant comes back with the key.
    cam.stop()
    check("restart: Home Assistant sees it gone", until(lambda: states()["switch.burbumara_es_camara"]["state"] == "unavailable", 60) is not None)
    cam.start()
    check("restart: and back, encrypted", until(lambda: states()["switch.burbumara_es_camara"]["state"] == "on", 90) is not None)
    cam.stop()

    print("---")
    print("ALL OK" if fails == 0 else f"{fails} FAILED")
    return fails


if __name__ == "__main__":
    sys.exit(1 if main() else 0)
