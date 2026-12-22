# What tools/bus-check/check.sh runs in: the build image (docker/), with the parts of webOS its toolchain brings (the
# bus's hub, luna-send, the libraries) and a C library for the TV's 32-bit ARM programs, which Docker runs emulated.
FROM homeplus-build
# (armel's two packages are unpacked, not installed: apt wants one version for every architecture, and Debian's updates to
# this release no longer come for armel)
RUN dpkg --add-architecture armel \
 && apt-get update \
 && apt-get install -y --no-install-recommends procps \
 && mkdir /tmp/armel && cd /tmp/armel \
 && apt-get download libc6:armel zlib1g:armel \
 && for deb in *.deb; do dpkg -x "$deb" . || exit 1; done \
 && cp -a lib/. /lib/ \
 && rm -rf /tmp/armel /var/lib/apt/lists/*
# (the toolchain's own C library is for linking: it doesn't run)
RUN set -e; root=$("$WEBOS_SDK/bin/arm-webos-linux-gnueabi-gcc" -print-sysroot); \
    mkdir -p /tv/lib /etc/luna-service2; \
    cp -a "$root"/usr/lib/*.so* "$root"/lib/*.so* /tv/lib/; \
    cd /tv/lib; \
    rm -f ld-* libc-* libc.so* libpthread* libdl* libm-* libm.so* librt* libresolv* libnsl* libutil* libcrypt-* \
          libcrypt.so* libnss* libanl* libthread_db* libBroken* libSegFault* libmemusage* libpcprofile* libz.so*; \
    cp -a "$root/usr/sbin/ls-hubd" "$root/usr/bin/luna-send" /usr/local/bin/; \
    cp "$root/etc/luna-service2/ls-hubd.conf" /etc/luna-service2/; \
    cp -a "$root/usr/share/luna-service2" /usr/share/
ENV LD_LIBRARY_PATH=/tv/lib
CMD ["tools/bus-check/check.sh"]
