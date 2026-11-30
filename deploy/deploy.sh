#!/usr/bin/env bash
# Systole - copy a QNX build to the target over SSH and (re)start it.
#   deploy/deploy.sh [user@target] [build-dir]      (defaults: root@172.31.1.78 build/qnx-x86_64)
set -euo pipefail
TARGET=${1:-root@172.31.1.78}
BUILD=${2:-build/qnx-x86_64}
OPTS=(-o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR)

cd "$(dirname "$0")/.."
echo "deploy: $BUILD -> $TARGET:/data/systole/bin"
ssh -n "${OPTS[@]}" "$TARGET" 'mkdir -p /data/systole/bin; if [ -x /data/systole/bin/systole.sh ]; then /data/systole/bin/systole.sh stop; fi' || true
scp -q "${OPTS[@]}" "$BUILD"/bin/* deploy/systole.sh deploy/fault_test.sh "$TARGET":/data/systole/bin/
ssh -n "${OPTS[@]}" "$TARGET" 'chmod 755 /data/systole/bin/*; /data/systole/bin/systole.sh start'
