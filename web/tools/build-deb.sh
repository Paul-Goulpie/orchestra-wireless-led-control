#!/bin/sh
# build-deb.sh — package an already built orchgateway-web binary as a .deb
#
# Usage: tools/build-deb.sh <binary> <deb-arch> [output-dir]
# Normally called by `make deb`. Plain dpkg-deb (no debhelper, no root).
# Environment: DEB_MAINTAINER (default: git user.name <user.email>).

set -eu
umask 022

BIN=${1:?binary path required}
ARCH=${2:?debian architecture required (arm64, armhf, amd64)}
OUT=${3:-$(dirname "$BIN")}

WEB=$(cd "$(dirname "$0")/.." && pwd)
REPO=$(cd "$WEB/.." && pwd)
PKG=orchgateway-web

VERSION=$(sed -n 's/^const version = "\(.*\)"/\1/p' "$WEB/main.go")
[ -n "$VERSION" ] || { echo "version not found in main.go" >&2; exit 1; }

if [ -z "${DEB_MAINTAINER:-}" ]; then
    name=$(git -C "$REPO" config user.name 2>/dev/null || true)
    mail=$(git -C "$REPO" config user.email 2>/dev/null || true)
    DEB_MAINTAINER="${name:-orchgateway} <${mail:-root@localhost}>"
fi

STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT
ROOT=$STAGE/${PKG}_${VERSION}_${ARCH}

install -D -m 755 "$BIN" "$ROOT/usr/bin/orchgateway-web"
install -D -m 644 "$WEB/systemd/orchgateway-web.service" \
    "$ROOT/usr/lib/systemd/system/orchgateway-web.service"
install -D -m 644 "$WEB/avahi/orchgateway-web.service" \
    "$ROOT/etc/avahi/services/orchgateway-web.service"
install -D -m 644 "$WEB/README.md" "$ROOT/usr/share/doc/$PKG/README.md"
install -D -m 644 "$REPO/LICENSE"  "$ROOT/usr/share/doc/$PKG/copyright"

mkdir -p "$ROOT/DEBIAN"
echo /etc/avahi/services/orchgateway-web.service > "$ROOT/DEBIAN/conffiles"
INSTALLED_SIZE=$(du -sk "$ROOT" | cut -f1)

cat > "$ROOT/DEBIAN/control" <<CTRL
Package: $PKG
Version: $VERSION
Architecture: $ARCH
Maintainer: $DEB_MAINTAINER
Installed-Size: $INSTALLED_SIZE
Depends: orchgateway (>= 1.8.0), adduser
Recommends: avahi-daemon
Section: misc
Priority: optional
Description: web interface of the Orchestra wireless LED gateway
 Dashboard (sACN sources, radio activity, live node colours), configuration
 editor with validation, history and import/export, live logs, show
 control (blackout, test patterns, identify), radio spectrum scan, show
 lock mode. Password protected; announced over mDNS (http://<host>.local/).
 Talks to orchgateway over D-Bus; static Go binary with the UI embedded.
CTRL

cat > "$ROOT/DEBIAN/postinst" <<'SCRIPT'
#!/bin/sh
set -e
if [ "$1" = "configure" ]; then
    if ! getent passwd orchgateway-web >/dev/null; then
        adduser --system --group --no-create-home --home /var/lib/orchgateway-web \
                --gecos "orchgateway web interface" orchgateway-web >/dev/null
    fi
    # D-Bus control interface and journal access
    usermod -a -G orchgateway,systemd-journal orchgateway-web
    if [ -d /run/systemd/system ]; then
        systemctl daemon-reload
        systemctl enable orchgateway-web.service >/dev/null 2>&1 || true
        systemctl restart orchgateway-web.service || true
        if [ ! -s /var/lib/orchgateway-web/settings.json ]; then
            echo "orchgateway-web: open http://$(hostname).local/ or http://$(hostname -I 2>/dev/null | cut -d' ' -f1)/ to choose the password"
        fi
    fi
fi
exit 0
SCRIPT

cat > "$ROOT/DEBIAN/prerm" <<'SCRIPT'
#!/bin/sh
set -e
if [ "$1" = "remove" ] && [ -d /run/systemd/system ]; then
    systemctl stop orchgateway-web.service || true
    systemctl disable orchgateway-web.service >/dev/null 2>&1 || true
fi
exit 0
SCRIPT

cat > "$ROOT/DEBIAN/postrm" <<'SCRIPT'
#!/bin/sh
set -e
if [ -d /run/systemd/system ]; then
    systemctl daemon-reload || true
fi
if [ "$1" = "purge" ]; then
    rm -rf /var/lib/orchgateway-web
    if getent passwd orchgateway-web >/dev/null; then
        deluser --system orchgateway-web >/dev/null 2>&1 || true
    fi
fi
exit 0
SCRIPT

chmod 755 "$ROOT/DEBIAN/postinst" "$ROOT/DEBIAN/prerm" "$ROOT/DEBIAN/postrm"

mkdir -p "$OUT"
dpkg-deb --root-owner-group -Zxz --build "$ROOT" "$OUT/${PKG}_${VERSION}_${ARCH}.deb" >/dev/null
echo "Built: $OUT/${PKG}_${VERSION}_${ARCH}.deb"
