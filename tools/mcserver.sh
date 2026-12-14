#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# The Minecraft 1.8.8 test server for the board's client (docs/MINECRAFT_PLAN.md).
#
#   tools/mcserver.sh start | stop | status | log | cmd 'COMMAND'
#   MC_WORLD=normal tools/mcserver.sh ...    the same for a second server
#
# The first server (build/mcserver/server, port 25565) has a superflat world;
# MC_WORLD=normal runs another beside it (build/mcserver/server-normal, port
# 25566) with the default terrain generator: hills, caves, water, trees.
#
# Expects build/mcserver/jre (a Java 8 runtime) and build/mcserver/paper-1.8.8-445.jar;
# the plan says where they come from. The world, settings and logs are in
# build/mcserver/server, outside the repository. Running the server means
# accepting the Minecraft EULA: `start` writes eula.txt only when MC_EULA=yes.
# `cmd` types a console command into the server through a named pipe
# (server/console.in, only this user can write it) and shows its output.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
DIR=$ROOT/build/mcserver
case "${MC_WORLD:-flat}" in
flat) RUN=$DIR/server PORT=25565 TYPE=FLAT ;;
normal) RUN=$DIR/server-normal PORT=25566 TYPE=DEFAULT ;;
*) echo "mcserver: MC_WORLD is flat or normal" >&2; exit 2 ;;
esac
JAVA=$DIR/jre/Contents/Home/bin/java
JAR=$DIR/paper-1.8.8-445.jar
PID=$RUN/server.pid
FIFO=$RUN/console.in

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
    # Development settings: offline, no packet compression, a small view,
    # nothing that floods the client with entities.
    cat > "$RUN/server.properties" <<EOF
online-mode=false
network-compression-threshold=-1
server-port=$PORT
level-type=$TYPE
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
enable-rcon=false
enable-query=false
EOF
}

# Type a line into the server's console and show what it printed meanwhile.
console() {
    before=$(wc -l < "$RUN/console.log")
    printf '%s\n' "$1" > "$FIFO"
    sleep "${2:-1}"
    tail -n +"$((before + 1))" "$RUN/console.log"
}

case "${1:-status}" in
start)
    running && { echo "mcserver: already running (pid $(cat "$PID"))"; exit 0; }
    setup
    cd "$RUN"
    [ -p "$FIFO" ] || { rm -f "$FIFO"; mkfifo -m 600 "$FIFO"; }
    # The server reads its console from the pipe, opened for reading and
    # writing so that it never sees an end of file between commands.
    nohup sh -c 'exec 3<>"$1"; shift; exec "$@" <&3' sh "$FIFO" \
        "$JAVA" -Xms512M -Xmx1G -jar "$JAR" nogui > console.log 2>&1 &
    echo $! > "$PID"
    for _ in $(seq 1 120); do
        grep -q 'Done (' console.log 2>/dev/null && { grep 'Done (' console.log; exit 0; }
        running || { tail -20 console.log; echo "mcserver: exited" >&2; exit 1; }
        sleep 1
    done
    echo "mcserver: still starting, see tools/mcserver.sh log" ;;
stop)
    running || { echo "mcserver: not running"; exit 0; }
    printf 'stop\n' > "$FIFO"
    for _ in $(seq 1 60); do running || break; sleep 1; done
    running && kill -TERM "$(cat "$PID")"     # Bukkit also saves the worlds on SIGTERM
    for _ in $(seq 1 30); do running || break; sleep 1; done
    rm -f "$PID"
    echo "mcserver: stopped" ;;
status)
    if running; then echo "mcserver: running, pid $(cat "$PID"), port $PORT"; else echo "mcserver: stopped"; fi ;;
log) tail -n "${2:-40}" "$RUN/console.log" ;;
cmd) running || { echo "mcserver: not running" >&2; exit 1; }; console "$2" "${3:-1}" ;;
*) sed -n '3,18p' "$0" | sed 's/^# \{0,1\}//'; exit 2 ;;
esac
