# The scbl-nx builder: everything needed to turn your own copy of the game into the Switch NRO, and nothing of the
# game itself. Arch Linux with devkitPro's Switch toolchain, Python for the extractor and the recompiler, and this
# repository's sources. The game comes in only when the container runs, from a folder you mount, and the NRO is made
# there, on your computer (docker/entrypoint.sh, build-nro-docker.sh).
FROM archlinux:base-devel
# ties the published image to its repository on GitHub (ghcr.io lists it there and takes its description)
LABEL org.opencontainers.image.source=https://github.com/itouchdennis/scbl-nx \
      org.opencontainers.image.description="Builds the scbl-nx Switch NRO from your own copy of the game; holds no game data" \
      org.opencontainers.image.licenses=MPL-2.0

# host packages: the build tools, Python with pycryptodome for the disc image extractor, rsync for the game files
RUN pacman-key --init && pacman-key --populate archlinux && \
    pacman -Syu --noconfirm --needed git cmake ninja python python-pycryptodome rsync && \
    pacman -Scc --noconfirm

# devkitPro's pacman repositories and the Switch toolchain (https://devkitpro.org/wiki/devkitPro_pacman)
RUN pacman-key --recv BC26F752D25B92CE272E0F44F7FD5492264BB9D0 --keyserver hkps://keyserver.ubuntu.com && \
    pacman-key --lsign BC26F752D25B92CE272E0F44F7FD5492264BB9D0 && \
    pacman -U --noconfirm https://pkg.devkitpro.org/devkitpro-keyring.pkg.tar.zst && \
    printf '\n[dkp-libs]\nServer = https://pkg.devkitpro.org/packages\n\n[dkp-linux]\nServer = https://pkg.devkitpro.org/packages/linux/$arch/\n' \
        >> /etc/pacman.conf && \
    pacman -Sy --noconfirm --needed switch-dev switch-zlib && \
    pacman -Scc --noconfirm
ENV DEVKITPRO=/opt/devkitpro

# this repository (sources only: .dockerignore)
COPY . /opt/scbl
RUN chmod -R a+rX /opt/scbl

# run as your own user (build-nro-docker.sh passes --user): a home anyone can write to
ENV HOME=/tmp
WORKDIR /opt/scbl
ENTRYPOINT ["/opt/scbl/docker/entrypoint.sh"]
