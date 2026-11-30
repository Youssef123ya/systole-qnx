#!/bin/sh
# Systole - start/stop on the QNX target.   systole.sh start|stop|restart|status
BIN=${SYSTOLE_BIN:-/data/systole/bin}

case "$1" in
start)
    if pidin -P supervisord >/dev/null 2>&1 && pidin -P supervisord | grep -q supervisord; then
        echo "systole: already running"
        exit 0
    fi
    "$BIN/supervisord" -b -d "$BIN"
    sleep 2
    "$BIN/systolectl" status
    ;;
stop)
    slay -f supervisord >/dev/null 2>&1
    sleep 1
    for p in loadgen gatewayd aiclassd shadowd vitalsd ecgsimd; do slay -f -s SIGKILL "$p" >/dev/null 2>&1; done
    echo "systole: stopped"
    ;;
restart)
    "$0" stop
    sleep 1
    "$0" start
    ;;
status)
    "$BIN/systolectl" status
    ;;
*)
    echo "usage: $0 start|stop|restart|status"
    exit 2
    ;;
esac
