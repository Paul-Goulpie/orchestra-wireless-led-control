#!/bin/sh
# build-deb.sh — package an already built orchgateway binary as a .deb
#
# Usage: tools/build-deb.sh <binary> <deb-arch> [output-dir]
#   e.g. tools/build-deb.sh build/aarch64-linux-gnu/orchgateway arm64 build/aarch64-linux-gnu
#
# Normally called by `make deb`. Uses plain dpkg-deb (no debhelper, no root).
# Environment: OBJDUMP (objdump for the target, to compute the glibc
# dependency), DEB_MAINTAINER (default: git user.name <user.email>).
#
# Package layout:
#   /usr/bin/orchgateway
#   /usr/lib/systemd/system/orchgateway.service
#   /usr/share/dbus-1/system.d/org.orchestra.Gateway1.conf   D-Bus policy
#   /usr/share/orchgateway/orchgateway.json   default config (copied to
#                                             /etc/orchgateway.json by postinst
#                                             if absent, pins set for RPi)
#   /usr/share/orchgateway/tools/             nrf24-check.py, sacn-bench.py
#   /usr/share/doc/orchgateway/               README, INSTALL, SPI wiring, copyright

set -eu
umask 022

BIN=${1:?binary path required}
ARCH=${2:?debian architecture required (arm64, armhf, amd64...)}
OUT=${3:-$(dirname "$BIN")}
OBJDUMP=${OBJDUMP:-objdump}

GW=$(cd "$(dirname "$0")/.." && pwd)
REPO=$(cd "$GW/.." && pwd)
PKG=orchgateway

VERSION=$(sed -n 's/^#define APP_VERSION "\(.*\)"/\1/p' "$GW/src/version.h")
[ -n "$VERSION" ] || { echo "APP_VERSION not found in src/version.h" >&2; exit 1; }

if [ -z "${DEB_MAINTAINER:-}" ]; then
    name=$(git -C "$REPO" config user.name 2>/dev/null || true)
    mail=$(git -C "$REPO" config user.email 2>/dev/null || true)
    DEB_MAINTAINER="${name:-orchgateway} <${mail:-root@localhost}>"
fi

# Highest GLIBC symbol version required by the binary
GLIBC=$("$OBJDUMP" -T "$BIN" 2>/dev/null | grep -o 'GLIBC_[0-9.]*' | sed 's/GLIBC_//' \
        | sort -uV | tail -1)
DEPENDS="libc6${GLIBC:+ (>= $GLIBC)}, libsystemd0 (>= 243), dbus"

STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT
ROOT=$STAGE/${PKG}_${VERSION}_${ARCH}

# ---- Files -------------------------------------------------------------------

install -D -m 755 "$BIN" "$ROOT/usr/bin/orchgateway"

mkdir -p "$ROOT/usr/lib/systemd/system"
sed 's|/usr/local/bin/orchgateway|/usr/bin/orchgateway|' \
    "$GW/systemd/orchgateway.service" > "$ROOT/usr/lib/systemd/system/orchgateway.service"
chmod 644 "$ROOT/usr/lib/systemd/system/orchgateway.service"

install -D -m 644 "$GW/dbus/org.orchestra.Gateway1.conf" \
    "$ROOT/usr/share/dbus-1/system.d/org.orchestra.Gateway1.conf"
install -D -m 644 "$GW/resources/default_config.json" "$ROOT/usr/share/orchgateway/orchgateway.json"
install -D -m 755 "$GW/tools/nrf24-check.py" "$ROOT/usr/share/orchgateway/tools/nrf24-check.py"
install -D -m 755 "$GW/tools/sacn-bench.py"  "$ROOT/usr/share/orchgateway/tools/sacn-bench.py"

DOC=$ROOT/usr/share/doc/$PKG
install -D -m 644 "$REPO/README.md"          "$DOC/README.md"
install -D -m 644 "$GW/docs/INSTALL.md"      "$DOC/INSTALL.md"
install -D -m 644 "$GW/docs/spi-wiring.md"   "$DOC/spi-wiring.md"
install -D -m 644 "$REPO/LICENSE"            "$DOC/copyright"

# ---- Control files -----------------------------------------------------------

mkdir -p "$ROOT/DEBIAN"
INSTALLED_SIZE=$(du -sk "$ROOT" | cut -f1)

cat > "$ROOT/DEBIAN/control" <<EOF
Package: $PKG
Version: $VERSION
Architecture: $ARCH
Maintainer: $DEB_MAINTAINER
Installed-Size: $INSTALLED_SIZE
Depends: $DEPENDS
Suggests: python3, gpiod
Section: misc
Priority: optional
Description: Orchestra wireless LED gateway (sACN to nRF24L01+)
 Receives sACN (E1.31) DMX universes, e.g. from QLC+, and forwards them as
 NRF24L01+ radio packets to up to 60 wearable RF-Nano LED nodes.
 .
 Statically linked against RF24, sACN/EtcPal, cJSON and libstdc++.
 Runs as a systemd service configured by /etc/orchgateway.json, which can be
 changed live through the org.orchestra.Gateway1 D-Bus interface (members of
 the orchgateway group) or reloaded with systemctl reload.
EOF

cat > "$ROOT/DEBIAN/postinst" <<'EOF'
#!/bin/sh
set -e
CONF=/etc/orchgateway.json

if [ "$1" = "configure" ]; then
    # Group allowed to use the D-Bus control interface
    if ! getent group orchgateway >/dev/null; then
        addgroup --system orchgateway >/dev/null 2>&1 || groupadd --system orchgateway
    fi
    if [ -d /run/dbus ]; then
        # Load the policy now (dbus-daemon also notices new files itself)
        dbus-send --system --type=method_call --dest=org.freedesktop.DBus \
            / org.freedesktop.DBus.ReloadConfig >/dev/null 2>&1 || true
    fi

    # The config is not a dpkg conffile: it is created once, then left alone
    # (kept on upgrade and remove, deleted on purge).
    if [ ! -e "$CONF" ]; then
        install -m 644 /usr/share/orchgateway/orchgateway.json "$CONF"
        if grep -qs "Raspberry Pi" /proc/device-tree/model; then
            sed -i 's/"ce_pin": *0,/"ce_pin": 25,/; s/"irq_pin": *70/"irq_pin": 24/' "$CONF"
            echo "orchgateway: Raspberry Pi detected, CE=GPIO25 IRQ=GPIO24 in $CONF"
        fi
        echo "orchgateway: created $CONF"
    fi

    if [ -d /run/systemd/system ]; then
        systemctl daemon-reload
        systemctl enable orchgateway.service >/dev/null 2>&1 || true
        systemctl restart orchgateway.service || true
    fi
fi
exit 0
EOF

cat > "$ROOT/DEBIAN/prerm" <<'EOF'
#!/bin/sh
set -e
# On upgrade the service keeps running; postinst restarts it afterwards.
if [ "$1" = "remove" ] && [ -d /run/systemd/system ]; then
    systemctl stop orchgateway.service || true
    systemctl disable orchgateway.service >/dev/null 2>&1 || true
fi
exit 0
EOF

cat > "$ROOT/DEBIAN/postrm" <<'EOF'
#!/bin/sh
set -e
if [ -d /run/systemd/system ]; then
    systemctl daemon-reload || true
fi
if [ "$1" = "purge" ]; then
    rm -f /etc/orchgateway.json /etc/orchgateway.json.bak
    if getent group orchgateway >/dev/null; then
        delgroup --system orchgateway >/dev/null 2>&1 || groupdel orchgateway || true
    fi
fi
exit 0
EOF

chmod 755 "$ROOT/DEBIAN/postinst" "$ROOT/DEBIAN/prerm" "$ROOT/DEBIAN/postrm"

# ---- Build -------------------------------------------------------------------

mkdir -p "$OUT"
dpkg-deb --root-owner-group -Zxz --build "$ROOT" "$OUT/${PKG}_${VERSION}_${ARCH}.deb" >/dev/null
echo "Built: $OUT/${PKG}_${VERSION}_${ARCH}.deb"
