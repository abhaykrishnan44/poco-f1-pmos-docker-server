FROM alpine:3.20 AS compiler
RUN apk add --no-cache build-base libdrm-dev linux-headers
COPY poco_display.c menu.c early_init.c usb-relay.c /src/
RUN gcc -static -Os /src/early_init.c -o /early_init && \
    gcc -static -Os /src/usb-relay.c -o /usb-relay && \
    gcc -O2 -ffunction-sections -fdata-sections -I/usr/include/libdrm /src/menu.c -Wl,--gc-sections -ldrm -o /boot-menu
FROM alpine:3.20
RUN apk add --no-cache busybox-static libdrm cpio gzip dnsmasq && \
    mkdir -p /tree/bin /tree/lib /tree/dev /tree/proc /tree/sys /tree/sd /tree/newroot
COPY --from=compiler /early_init /tree/init
COPY --from=compiler /boot-menu /tree/bin/boot-menu
COPY --from=compiler /usb-relay /tree/bin/usb-relay
RUN cp /bin/busybox.static /tree/bin/busybox && \
    for app in gzip rm ip sh mount mkdir grep sed sleep cat ls head ln switch_root seq mdev mknod dmesg sync umount reboot sha256sum awk wc tr dd; do ln -s busybox /tree/bin/$app; done && \
    cp -L /lib/ld-musl-aarch64.so.1 /tree/lib/ld-musl-aarch64.so.1 && \
    cp -L /usr/lib/libdrm.so.2 /tree/lib/libdrm.so.2
RUN cp /usr/sbin/dnsmasq /tree/bin/usb-dhcp && \
    for lib in $(ldd /usr/sbin/dnsmasq | grep -oE '/[^ ]+\.so[^ ]*'); do cp -L "$lib" "/tree/lib/$(basename "$lib")"; done
RUN mkdir -p /tree/etc && printf 'root:x:0:0:root:/:/bin/sh\n' > /tree/etc/passwd && \
    printf 'root:x:0:\n' > /tree/etc/group
COPY android.img.gz /tree/android.img.gz
COPY init /tree/init.sh
RUN chmod 755 /tree/init /tree/init.sh /tree/bin/boot-menu && \
    cd /tree && find . -print0 | cpio --null -o -H newc | gzip -9 > /menu-initramfs.cpio.gz
