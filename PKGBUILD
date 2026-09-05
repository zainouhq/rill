# Maintainer: Peter Baricic <hi@zainou.com>
pkgname=rill
pkgver=0.1.0
pkgrel=1
pkgdesc="Keyboard-first RSS reader for Omarchy with FreshRSS sync"
arch=('x86_64')
url="https://github.com/zainou/rill"
license=('MIT')
depends=('qt6-base' 'qt6-declarative' 'qt6-webengine' 'qt6-svg' 'hicolor-icon-theme')
makedepends=('cmake' 'ninja' 'librsvg')
options=('!debug')

build() {
    cmake -S "$startdir" -B "$srcdir/build" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr -DRILL_BUILD_TESTS=OFF
    cmake --build "$srcdir/build"
}

package() {
    DESTDIR="$pkgdir" cmake --install "$srcdir/build"
    install -Dm644 "$startdir/LICENSE" "$pkgdir/usr/share/licenses/$pkgname/LICENSE"
}
