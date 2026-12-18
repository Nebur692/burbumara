# The image the benches run in (banco-agente.sh, banco-conf.sh, banco-vigia.sh,
# banco-ha.sh): gcc and mbedtls 3.6 (the cameras' mbedtls; Alpine and Debian
# releases with mbedtls 4 have another API), busybox, jct v1.2.1 (Thingino's),
# curl, and Home Assistant's own ESPHome library with aiohttp.
#
#   docker build -t burbumara-banco -f herramientas/banco.Dockerfile herramientas
#   docker run --rm -v "$PWD:/repo:ro" burbumara-banco bash /repo/herramientas/banco-agente.sh /bin/busybox /usr/local/bin/jct
#
# BurbuMara (c) Nebur692 - GPL-2.0
FROM python:3.13-slim-trixie
RUN apt-get update && apt-get install -y --no-install-recommends gcc libc6-dev libmbedtls-dev busybox curl git make ca-certificates \
 && git clone -q --depth 1 --branch v1.2.1 https://github.com/themactep/jct.git /tmp/jct && make -C /tmp/jct >/dev/null && install -m 755 /tmp/jct/jct /usr/local/bin/jct \
 && rm -rf /tmp/jct /var/lib/apt/lists/* && pip install --no-cache-dir aioesphomeapi==46.35.1 aiohttp
