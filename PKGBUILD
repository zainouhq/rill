# Maintainer: Peter Baricic <hi@zainou.com>
#
# Builds the checkout this file sits in ($startdir) rather than a release tarball, so source=() is
# empty. Run `makepkg -si` from the checkout; after uncommitted changes, `makepkg -sif`.
# Not "rill": the AUR has an unrelated rill (a River window manager), and yay -Sua treats a local
# package of the same name as that AUR one and "upgrades" it. Both ship /usr/bin/rill, hence conflicts.
pkgname=rill-reader
conflicts=('rill')
pkgver=0.1.0
pkgrel=1
pkgdesc="Keyboard-first RSS reader for Omarchy with FreshRSS sync"
arch=('x86_64')
url="https://github.com/zainou/rill"
license=('MIT' 'Apache-2.0')    # Rill, and the bundled Readability.js
depends=('qt6-base>=6.9' 'qt6-declarative>=6.9' 'qt6-webengine>=6.9' 'qt6-svg'
         'qt6-wayland' 'fontconfig' 'hicolor-icon-theme')
optdepends=('libsecret: system keyring access for Miniflux'
            'ttf-font-nerd: UI icons on desktops without a Nerd Font')
makedepends=('cmake>=3.25' 'ninja' 'librsvg' 'git')
options=('!debug')
source=()

# makepkg's default $srcdir is "$startdir/src", which here is Rill's own source tree (and -c/-C
# delete $srcdir), so its work directories go under the ignored build/ instead.
if [[ ${BUILDDIR:-} -ef ${startdir:-} ]]; then BUILDDIR="$startdir/build/makepkg"; fi

# The CMake version plus the commit, e.g. 0.1.0.r71.gbaa1c8f: makepkg -i installs an already-built
# package of the same version instead of building, so a version that never changes kept reinstalling
# the first build. makepkg writes the result back into pkgver= above.
pkgver() {
    local version
    version=$(sed -n 's/^project(rill VERSION \([0-9.]*\).*/\1/p' "$startdir/CMakeLists.txt")
    if git -C "$startdir" rev-parse --git-dir >/dev/null 2>&1; then
        printf '%s.r%s.g%s\n' "$version" "$(git -C "$startdir" rev-list --count HEAD)" "$(git -C "$startdir" rev-parse --short HEAD)"
    else
        printf '%s\n' "$version"
    fi
}

build() {
    cmake -S "$startdir" -B "$srcdir/build" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr -DCMAKE_INSTALL_LIBEXECDIR=lib -DRILL_BUILD_TESTS=OFF \
        -DRILL_BROWSER_MANIFESTS=ON
    cmake --build "$srcdir/build"
}

package() {
    DESTDIR="$pkgdir" cmake --install "$srcdir/build"
    mv "$pkgdir/usr/share/licenses/rill" "$pkgdir/usr/share/licenses/$pkgname"
}
