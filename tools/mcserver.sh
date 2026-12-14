#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# The Minecraft 1.8.8 test server for the board's client (docs/MINECRAFT_PLAN.md).
#
#   tools/mcserver.sh start | stop | status | log | cmd 'COMMAND'
#
# Expects build/mcserver/jre (a Java 8 runtime) and build/mcserver/paper-1.8.8-445.jar;
# the plan says where they come from. The world, settings and logs are in
# build/mcserver/server, outside the repository. Running the server means
# accepting the Minecraft EULA: `start` writes eula.txt only when MC_EULA=yes.
# `cmd` sends a console command over RCON (localhost only).
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
DIR=$ROOT/build/mcserver
RUN=$DIR/server
JAVA=$DIR/jre/Contents/Home/bin/java
JAR=$DIR/paper-1.8.8-445.jar
PID=$RUN/server.pid

running() { [ -f "$PID" ] && kill -0 "$(cat "$PID")" 2>/dev/null; }

setup() {
    [ -x "$JAVA" ] || { echo "mcserver: no Java 8 at $JAVA" >&2; exit 1; }
    [ -f "$JAR" ] || { echo "mcserver: no $JAR" >&2; exit 1; }
    mkdir -p "$RUN"
    if [ ! -f "$RUN/eula.txt" ] || ! grep -q '^eula=true' "$RUN/eula.txt"; then
        [ "${MC_EULA:-}" = yes ] || {
            echo "mcserver: accept the Minecraft EULA (https://aka.ms/MinecraftEULA) with MC_EULA=yes" >&2; exit 1; }
        echo 'eula=true' > "$RUN/eula.txt"
    fi
    [ -f "$RUN/server.properties" ] && return
    # Development settings: offline, no packet compression, a small flat world,
    # nothing that floods the client with entities.
    pass=$(LC_ALL=C tr -dc 'a-zA-Z0-9' < /dev/urandom | head -c 20)
    cat > "$RUN/server.properties" <<EOF
online-mode=false
network-compression-threshold=-1
server-port=25565
level-type=FLAT
generate-structures=false
view-distance=3
allow-flight=true
spawn-protection=0
max-players=4
gamemode=1
force-gamemode=false
difficulty=0
spawn-monsters=false
spawn-animals=false
spawn-npcs=false
pvp=false
snooper-enabled=false
motd=nnnix test server
enable-rcon=true
rcon.port=25575
rcon.password=$pass
EOF
}

rcon() {
    pass=$(sed -n 's/^rcon\.password=//p' "$RUN/server.properties")
    MC_RCON_PASS=$pass python3 -I -c '
import os, socket, struct, sys
def pkt(i, t, body):
    b = struct.pack("<ii", i, t) + body.encode() + b"\0\0"
    return struct.pack("<i", len(b)) + b
def recv(s):
    n = struct.unpack("<i", s.recv(4))[0]
    d = b""
    while len(d) < n: d += s.recv(n - len(d))
    return struct.unpack("<ii", d[:8]) + (d[8:-2].decode(errors="replace"),)
s = socket.create_connection(("127.0.0.1", 25575), timeout=5)
s.sendall(pkt(1, 3, os.environ["MC_RCON_PASS"]))
if recv(s)[0] == -1: sys.exit("mcserver: RCON login refused")
s.sendall(pkt(2, 2, sys.argv[1]))
print(recv(s)[2])
' "$1"
}

case "${1:-status}" in
start)
    running && { echo "mcserver: already running (pid $(cat "$PID"))"; exit 0; }
    setup
    cd "$RUN"
    nohup "$JAVA" -Xms512M -Xmx1G -jar "$JAR" nogui > console.log 2>&1 < /dev/null &
    echo $! > "$PID"
    for _ in $(seq 1 120); do
        grep -q 'Done (' console.log 2>/dev/null && { grep 'Done (' console.log; exit 0; }
        running || { tail -20 console.log; echo "mcserver: exited" >&2; exit 1; }
        sleep 1
    done
    echo "mcserver: still starting, see tools/mcserver.sh log" ;;
stop)
    running || { echo "mcserver: not running"; exit 0; }
    kill -TERM "$(cat "$PID")"           # Bukkit saves the worlds on SIGTERM
    for _ in $(seq 1 60); do running || break; sleep 1; done
    rm -f "$PID"
    echo "mcserver: stopped" ;;
status)
    if running; then echo "mcserver: running, pid $(cat "$PID"), port 25565"; else echo "mcserver: stopped"; fi ;;
log) tail -n "${2:-40}" "$RUN/console.log" ;;
cmd) running || { echo "mcserver: not running" >&2; exit 1; }; rcon "$2" ;;
*) sed -n '3,12p' "$0" | sed 's/^# \{0,1\}//'; exit 2 ;;
esac
