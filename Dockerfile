FROM alpine:3.20 AS dashboard
RUN apk add --no-cache build-base libdrm-dev linux-headers
COPY dashboard/src/poco_display.c /src/poco_display.c
RUN gcc -O2 -Wall -Wextra -I/usr/include/libdrm /src/poco_display.c -o /poco_display -ldrm

FROM alpine:3.20
RUN apk add --no-cache docker openssh libdrm iproute2 iptables ip6tables iw wpa_supplicant \
    util-linux e2fsprogs ca-certificates curl jq tzdata
COPY --from=dashboard /poco_display /usr/bin/poco_display
COPY rootfs/ /
# Only public keys are supplied by the operator. Host keys are generated on first boot.
COPY local/authorized_keys /etc/ssh/poco-control-keys
RUN mkdir -p /var/lib/poco /var/lib/docker /run /root/.ssh /firmware /persist /vendor && \
    chmod 700 /var/lib/poco /root/.ssh && chmod 600 /etc/ssh/poco-control-keys && \
    chmod 755 /etc/poco/boot /usr/sbin/poco-* && rm -f /etc/ssh/ssh_host_*
