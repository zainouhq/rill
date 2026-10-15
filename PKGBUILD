# Maintainer: Peter Baricic <hi@zainou.com>
#
# Builds the checkout this file sits in ($startdir) rather than a release tarball, so source=() is
# empty and pkgver() follows the version in CMakeLists.txt. Run `makepkg -si` from the checkout.
pkgname=rill
pkgver=0.1.0
pkgrel=1
pkgdesc="Keyboard-first RSS reader for Omarchy with FreshRSS sync"
arch=('x86_64')
url="https://github.com/zainou/rill"
license=('MIT' 'Apache-2.0')    # Rill, and the bundled Readability.js
depends=('qt6-base' 'qt6-declarative' 'qt6-webengine' 'qt6-svg' 'hicolor-icon-theme')
makedepends=('cmake' 'ninja' 'librsvg')
options=('!debug')
source=()

# makepkg's default $srcdir is "$startdir/src", which here is Rill's own source tree (and -c/-C
# delete $srcdir), so its work directories go under the ignored build/ instead.
if [[ ${BUILDDIR:-} -ef ${startdir:-} ]]; then BUILDDIR="$startdir/build/makepkg"; fi

pkgver() {
    sed -n 's/^project(rill VERSION \([0-9.]*\).*/\1/p' "$startdir/CMakeLists.txt"
}

build() {
    cmake -S "$startdir" -B "$srcdir/build" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr -DRILL_BUILD_TESTS=OFF
    cmake --build "$srcdir/build"
}

package() {
    DESTDIR="$pkgdir" cmake --install "$srcdir/build"
}
