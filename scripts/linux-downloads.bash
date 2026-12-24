# For scripts/verify-downloads.sh and scripts/assemble-release.sh, which define fail().
# linux_downloads DIR: DIR holds exactly the files that a release offers for Linux and SHA256SUMS, whose checksums
# match. Sets listed, appimage, package and version.
linux_downloads() {
    local present patch expected
    (cd "$1" && sha256sum --quiet --strict -c SHA256SUMS) || fail "the checksums do not match"
    listed=$(cut -c67- "$1/SHA256SUMS" | LC_ALL=C sort)
    present=$(find "$1" -mindepth 1 -printf '%P\n' | grep -vx SHA256SUMS | LC_ALL=C sort)
    [[ $listed == "$present" ]] || fail "SHA256SUMS does not list exactly the files beside it"
    appimage=$(grep -xE 'Rill-[0-9]+\.[0-9]+\.[0-9]+-x86_64\.AppImage' <<< "$listed") || fail "there is no AppImage"
    package=$(grep -xE 'rill-reader-[0-9.]+\.r[0-9]+\.g[0-9a-f]+-[0-9]+-x86_64\.pkg\.tar\.zst' <<< "$listed") || fail "there is no Arch package"
    version=${appimage#Rill-}
    version=${version%-x86_64.AppImage}
    [[ $package == "rill-reader-$version.r"* ]] || fail "$appimage and $package are different versions"
    # Only once a version is published.
    patch=$(grep -xE "${appimage%.AppImage}-from-[0-9.]+\\.patch" <<< "$listed" || true)
    # shellcheck disable=SC2086 # no word without a patch
    expected=$(printf '%s\n' "$appimage" "$package" $patch LICENSE-{Monocypher,Qt-GPL-3,Qt-LGPL-3,Readability,Rill,xcb-util-cursor,zstd}.txt | LC_ALL=C sort)
    [[ $listed == "$expected" ]] || fail "expected these files: $expected"
}
