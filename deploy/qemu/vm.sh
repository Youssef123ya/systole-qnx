#!/usr/bin/env bash
# Systole - QNX 8.0 x86_64 virtual machine under QEMU/KVM (Linux or WSL2 host), built with mkqnximage.
#
#   deploy/qemu/vm.sh build     create the VM image in ~/qnxvm (4 CPUs, 1 GB, SSH key login)
#   deploy/qemu/vm.sh start     set up br0 + DHCP, boot the VM headless, print its IP, stay attached
#   deploy/qemu/vm.sh stop      stop the VM
#   deploy/qemu/vm.sh ip        print the VM's IP address
#
# Needs: QNX SDP 8.0 (QNX_SDP, default ~/qnx800), qemu-system-x86, bridge-utils, net-tools, dnsmasq-base.
# Run as root (the bridge, TAP and DHCP setup need it). Under WSL2 the "start" command keeps a
# session attached so the distribution is not shut down while the VM is running.
set -euo pipefail
QNX_SDP=${QNX_SDP:-$HOME/qnx800}
VMDIR=${VMDIR:-$HOME/qnxvm}
# shellcheck disable=SC1091
source "$QNX_SDP/qnxsdp-env.sh" >/dev/null

setup_net() {
    local helper=/usr/lib/qemu/qemu-bridge-helper conf
    conf=$(strings "$helper" | grep /bridge.conf | head -n 1 || true)   # head closes the pipe early
    # mkqnximage's own setup script (qemu/net.sh), called with the arguments it expects
    bash "$QNX_HOST/../../common/mkqnximage/qemu/net.sh" "$helper" "$conf" nat br1 >/dev/null 2>&1 || true
    ip link show br0 >/dev/null 2>&1 || { brctl addbr br0; ifconfig br0 172.31.1.1/24 up; }
    # net.sh passes lo0 (QNX naming) to dnsmasq, which then collides with WSL's DNS proxy on lo
    if ! pgrep -f "dnsmasq --interface=br0" >/dev/null; then
        pkill -f "interface=br0" 2>/dev/null || true
        dnsmasq --interface=br0 --bind-interfaces --except-interface=lo --port=0 \
                --dhcp-range=172.31.1.2,172.31.1.254 --dhcp-leasefile=/var/lib/misc/qnx-br0.leases
    fi
}

vm_ip() {
    local ip
    ip=$(awk '{print $3}' /var/lib/misc/qnx-br0.leases 2>/dev/null | tail -n 1 || true)
    [ -n "$ip" ] || ip=$(ip -4 neigh show dev br0 2>/dev/null | awk '/REACHABLE|STALE|DELAY/ {print $1}' | tail -n 1 || true)
    echo "$ip"
}

case "${1:-}" in
build)
    [ -f "$HOME/.ssh/id_ed25519" ] || ssh-keygen -q -t ed25519 -N '' -f "$HOME/.ssh/id_ed25519"
    mkdir -p "$VMDIR" && cd "$VMDIR"
    mkqnximage --type=qemu --arch=x86_64 --cpu=4 --ram=1G --hostname=systole \
               --ssh-ident="$HOME/.ssh/id_ed25519.pub" --noprompt --build
    ;;
start)
    setup_net
    cd "$VMDIR"
    mkqnximage --run=-h </dev/null >/dev/null 2>&1 &
    for _ in $(seq 1 60); do
        ip=$(vm_ip)
        if [ -n "$ip" ] && timeout 3 ssh -n -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null \
               -o LogLevel=ERROR -o BatchMode=yes -o ConnectTimeout=2 "root@$ip" true 2>/dev/null; then
            echo "QNX VM up at $ip"
            break
        fi
        sleep 2
    done
    exec sleep infinity            # keep the WSL distribution (and the VM) alive
    ;;
stop)
    cd "$VMDIR" && mkqnximage --stop || pkill -f qemu-system-x86_64 || true
    ;;
ip)
    vm_ip
    ;;
*)
    echo "usage: $0 build|start|stop|ip"
    exit 2
    ;;
esac
