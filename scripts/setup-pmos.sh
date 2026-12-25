#!/bin/sh
# One-shot post-install setup for POCO F1 (beryllium) running postmarketOS v26.12 (systemd).
# Works identically for BOTH:
#   - Mode A: Single boot (internal UFS userdata, no SD card, no Android)
#   - Mode B: Dual boot (native ext2/ext4 SD card with Android 12)
#
# Run as root on the phone:
#   sh setup-pmos.sh [--debloat] [--install-portainer] [--install-portainer-agent]
set -eu

INSTALL_PORTAINER_CE=0
INSTALL_PORTAINER_AGENT=0
DO_DEBLOAT=0
for arg in "$@"; do
    case "$arg" in
        --install-portainer) INSTALL_PORTAINER_CE=1 ;;
        --install-portainer-agent) INSTALL_PORTAINER_AGENT=1 ;;
        --debloat) DO_DEBLOAT=1 ;;
        -h|--help)
            echo "Usage: sh $0 [--debloat] [--install-portainer] [--install-portainer-agent]"
            exit 0
            ;;
        *)
            echo "Unknown option: $arg" >&2
            exit 1
            ;;
    esac
done

[ "$(id -u)" = 0 ] || { echo "Run as root." >&2; exit 1; }

echo "[1/7] Preventing apk updates from overwriting the boot partition..."
if [ -f /usr/share/deviceinfo/deviceinfo ]; then
    if grep -q '^deviceinfo_flash_kernel_on_update=' /usr/share/deviceinfo/deviceinfo; then
        sed -i 's/^deviceinfo_flash_kernel_on_update=.*/deviceinfo_flash_kernel_on_update="false"/' /usr/share/deviceinfo/deviceinfo
    else
        printf '\ndeviceinfo_flash_kernel_on_update="false"\n' >> /usr/share/deviceinfo/deviceinfo
    fi
fi

echo "[2/7] Pinning core packages and installing Docker + nftables..."
apk add --no-cache \
    iproute2 libdrm networkmanager networkmanager-cli networkmanager-wifi networkmanager-systemd \
    openssh-nftrules postmarketos-config-nftables-networkmanager \
    wpa_supplicant wpa_supplicant-systemd rmtfs tqftpserv \
    docker docker-systemd nftables nftables-systemd iw curl jq

if [ "$DO_DEBLOAT" = 1 ]; then
    echo "[2b] Disabling unused desktop/modem/getty services..."
    for u in tinydm bluetooth ModemManager q6voiced 81voltd hexagonrpcd-sdsp \
             iio-sensor-proxy avahi-daemon hkdm routewrangler rtkit-daemon upower \
             msm-modem-uim-selection polkit bootmac@bluetooth getty@tty1 \
             serial-getty@ttyMSM0 modem-gnss NetworkManager-wait-online \
             systemd-coredumpd systemd-pstore systemd-sysext systemd-confext \
             systemd-tpm2-clear systemd-boot-update systemd-boot-clear-sysfail \
             hexagonrpcd-adsp-sensorspd hexagonrpcd-adsp-rootpd; do
        systemctl disable "$u.service" 2>/dev/null || true
    done
    for u in bootmac@bluetooth getty@tty1 serial-getty@ttyMSM0 \
             systemd-coredumpd NetworkManager-wait-online; do
        systemctl mask "$u.service" 2>/dev/null || true
    done
fi

echo "[3/7] Locking deterministic Wi-Fi MAC address..."
mkdir -p /etc/NetworkManager/conf.d
cat > /etc/NetworkManager/conf.d/10-poco-stable-mac.conf << 'EOF'
[device]
wifi.scan-rand-mac-address=no

[connection]
wifi.cloned-mac-address=preserve
EOF

echo "[4/7] Allowing web dashboard ports (80, 8080) over Wi-Fi in nftables..."
mkdir -p /etc/nftables.d
cat > /etc/nftables.d/52_poco_dash.nft << 'EOF'
#!/usr/sbin/nft -f
table inet filter {
	chain input {
		iifname "wlan*" tcp dport { 80, 8080 } accept comment "Allow POCO web dashboard over Wi-Fi"
	}
}
EOF
systemctl enable --now nftables.service 2>/dev/null || true
command -v nft >/dev/null 2>&1 && nft -f /etc/nftables.d/52_poco_dash.nft 2>/dev/null || true

echo "[5/7] Blacklisting failing qcom,fastrpc probe loop and stopping SLPI watchdog..."
mkdir -p /etc/modprobe.d
cat > /etc/modprobe.d/blacklist-fastrpc.conf << 'EOF'
blacklist fastrpc
install fastrpc /bin/true
EOF
cat > /etc/systemd/system/poco-stop-slpi.service << 'EOF'
[Unit]
Description=Stop unused SLPI remoteproc (prevents watchdog crash loop without fastrpc)
After=local-fs.target

[Service]
Type=oneshot
RemainAfterExit=yes
ExecStart=/bin/sh -c 'for r in /sys/class/remoteproc/remoteproc*; do [ "$(cat "$r/name" 2>/dev/null)" = "slpi" ] || continue; echo disabled > "$r/recovery" 2>/dev/null || true; echo stop > "$r/state" 2>/dev/null || true; done'

[Install]
WantedBy=multi-user.target
EOF

echo "[6/7] Configuring volatile journald and enabling core services..."
mkdir -p /etc/systemd/journald.conf.d
cat > /etc/systemd/journald.conf.d/10-volatile.conf << 'EOF'
[Journal]
Storage=volatile
RuntimeMaxUse=16M
EOF

mkdir -p /var/lib/poco /opt/docker
chmod 700 /var/lib/poco

cat > /usr/bin/poco-reboot-android << 'EOF'
#!/bin/sh
set -eu
IMG=/var/lib/poco/android_boot.img
SHA_FILE=/var/lib/poco/android_boot.sha256
BOOT=/dev/disk/by-partlabel/boot
[ -b "$BOOT" ] || BOOT=/dev/block/bootdevice/by-name/boot
[ -f "$IMG" ] || { echo "ERR $IMG missing"; exit 1; }
[ -f "$SHA_FILE" ] || { echo "ERR $SHA_FILE missing"; exit 1; }
[ -b "$BOOT" ] || { echo "ERR $BOOT missing"; exit 1; }
EXPECTED=$(awk 'NF {print $1; exit}' "$SHA_FILE")
[ "${#EXPECTED}" = 64 ] || { echo "ERR invalid checksum in $SHA_FILE"; exit 1; }
[ "$(wc -c < "$IMG" | tr -d ' ')" = 67108864 ] || { echo "ERR invalid backup size"; exit 1; }
[ "$(sha256sum "$IMG" | awk '{print $1}')" = "$EXPECTED" ] || { echo "ERR backup checksum mismatch"; exit 1; }
dd if="$IMG" of="$BOOT" bs=1048576 conv=fsync && sync
[ "$(sha256sum "$BOOT" | awk '{print $1}')" = "$EXPECTED" ] || { echo "ERR read-back mismatch"; exit 1; }
sync
/sbin/reboot
EOF
chmod 755 /usr/bin/poco-reboot-android

systemctl daemon-reload
systemctl enable --now poco-stop-slpi.service
systemctl enable docker.service sshd.service NetworkManager.service

if [ -x /usr/bin/poco_display ]; then
    cat > /etc/systemd/system/poco-display.service << 'EOF'
[Unit]
Description=POCO F1 DRM Touchscreen and Web Dashboard
After=local-fs.target network.target plymouth-quit.service
Wants=network.target

[Service]
Type=simple
ExecStartPre=-/bin/sh -c "command -v plymouth >/dev/null 2>&1 && plymouth quit || true; pkill -TERM plymouthd 2>/dev/null || true; sleep 0.3"
ExecStart=/usr/bin/poco_display
Restart=always
RestartSec=2

[Install]
WantedBy=multi-user.target
EOF
    systemctl daemon-reload
    systemctl enable --now poco-display.service
fi

if [ "$INSTALL_PORTAINER_CE" = 1 ]; then
    echo "[7/7] Starting Portainer CE on ports 9443 (HTTPS) and 9000 (HTTP)..."
    cat > /etc/nftables.d/53_portainer.nft << 'EOF'
#!/usr/sbin/nft -f
table inet filter {
	chain input {
		iifname "wlan*" tcp dport { 9000, 9443 } accept comment "Allow Portainer CE over Wi-Fi"
	}
}
EOF
    command -v nft >/dev/null 2>&1 && nft -f /etc/nftables.d/53_portainer.nft 2>/dev/null || true
    systemctl start docker.service
    docker volume create portainer_data >/dev/null 2>&1 || true
    docker rm -f portainer 2>/dev/null || true
    docker run -d \
        --name portainer \
        --restart=always \
        -p 9000:9000 \
        -p 9443:9443 \
        -v /var/run/docker.sock:/var/run/docker.sock \
        -v portainer_data:/data \
        portainer/portainer-ce:lts
fi

if [ "$INSTALL_PORTAINER_AGENT" = 1 ]; then
    echo "[7/7] Starting Portainer Agent on port 9001..."
    systemctl start docker.service
    docker rm -f portainer_agent 2>/dev/null || true
    docker run -d \
        -p 9001:9001 \
        --name portainer_agent \
        --restart=always \
        -v /var/run/docker.sock:/var/run/docker.sock \
        -v /var/lib/docker/volumes:/var/lib/docker/volumes \
        -v /:/host \
        portainer/agent:latest
fi

if [ "$INSTALL_PORTAINER_CE" = 0 ] && [ "$INSTALL_PORTAINER_AGENT" = 0 ]; then
    echo "[7/7] Done (skipped Portainer; pass --install-portainer or --install-portainer-agent to enable)."
fi

echo "Setup complete. Reboot once so blacklist-fastrpc and stable MAC fully apply."
