# The runner builds this file on its own, without the checkout as a context.
FROM docker.io/library/node:22-bookworm-slim AS node
FROM docker.io/library/ubuntu:24.04
COPY --from=node /usr/local/bin/node /usr/local/bin/node

RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        ca-certificates curl git python3 7zip file desktop-file-utils \
        build-essential cmake ninja-build pkg-config librsvg2-bin \
        libgl-dev libegl-dev libvulkan-dev libxkbcommon-dev libxkbcommon-x11-0 \
        libxcb-cursor0 libxcb-icccm4 libxcb-keysyms1 libxcb-shape0 libxcb-xinerama0 \
        libxcb-randr0 libxcb-render-util0 libx11-xcb1 libwayland-client0 libwayland-egl1 \
        libwayland-cursor0 libxcomposite1 libxfixes3 libxdamage1 libxrandr2 libxtst6 libdrm2 \
        libasound2t64 libnss3 libgbm1 libxshmfence1 libxkbfile1 libatk-bridge2.0-0t64 \
        libcups2t64 libpulse0 libopengl0 fontconfig fonts-dejavu-core \
    && rm -rf /var/lib/apt/lists/* && node --version

# Extract appimagetool and supply the runtime explicitly. CI needs no FUSE mount.
WORKDIR /opt/appimage
RUN curl -fsSL --retry 3 -o tool https://github.com/AppImage/appimagetool/releases/download/1.9.1/appimagetool-x86_64.AppImage \
    && echo 'ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0  tool' | sha256sum -c - \
    && chmod +x tool && ./tool --appimage-extract >/dev/null && rm tool \
    && curl -fsSL --retry 3 -o runtime https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-x86_64 \
    && echo '2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d  runtime' | sha256sum -c -

# Qt's Linux desktop kit, ICU and the separately versioned WebEngine extension.
# Each archive is extracted relative to the kit root except ICU, which goes in lib.
WORKDIR /opt/qt
RUN set -eu; \
    fetch() { \
        curl -fsSL --retry 3 -o /tmp/module.7z "https://download.qt.io/online/qtsdkrepository/linux_x64/$1"; \
        echo "$2  /tmp/module.7z" | sha256sum -c -; \
        7z x -y "-o${3:-.}" /tmp/module.7z >/dev/null; \
    }; \
    base=desktop/qt6_6121/qt6_6121/qt.qt6.6121; \
    kit=linux_gcc_64/6.12.1-0-202611180427; \
    suffix=-Linux-RHEL_9_6-GCC-Linux-RHEL_9_6-X86_64.7z; \
    fetch "$base.${kit}qtbase$suffix" 4d788ab11c38af56f0d6fead23cf6e133e5fb9c8c31ffe41bfc1df2a21c1dc39; \
    fetch "$base.${kit}qtdeclarative$suffix" f1099a9debf5c610ea4d59504dda85b62536febc62e68f47e47cb65c870f08d5; \
    fetch "$base.${kit}qtsvg$suffix" 7f1be015cf4adb403e671410931605da3ec4d446cd18407fdac16199dab2e75e; \
    fetch "$base.${kit}qttranslations$suffix" 08a80343d60079d763e92d12a8be58240a35677ccdcfc1beabe41164fef69546; \
    fetch "$base.${kit}qtwayland$suffix" df935afbc94287e2f916ce24d27758cbc63c3368eb194ba815c434ee8fc56565; \
    fetch "$base.${kit}icu-linux-Rhel8.6-x86_64.7z" 5e2f2e0016e4c3264a2eb38073e65f4a39b7aea8d48424e205551b3ac44c5937 lib; \
    fetch "$base.addons.qtpositioning.${kit}qtpositioning$suffix" 1fae32c57e8705fdd89b599dbadee8e532bfc517f2a58b9816aed5327ce82757; \
    fetch "$base.addons.qtwebchannel.${kit}qtwebchannel$suffix" 6ad2d82d50b13cb01fc10f19a347e6dfb4a79df2282173c87b7598297fccc338; \
    fetch "$base.addons.qtshadertools.${kit}qtshadertools$suffix" 2bedd95167d4af3ae0fde66bcf018cc464ebad151d4c9cbd6a085c1b807f43fb; \
    fetch "extensions/qtwebengine/6121/61401/x86_64/extensions.qtwebengine.6121.61401.linux_gcc_64/6.12.1-0-202612090532qtwebengine$suffix" 0e9981edd191e58285e050f82e38ed781f3e2bc3405891899b4ea536e31e31df; \
    rm /tmp/module.7z
ENV CMAKE_PREFIX_PATH=/opt/qt LANG=C.UTF-8
WORKDIR /work
