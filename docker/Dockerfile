# Build environment for the luckfox-pico SDK (same as the original
# luckfox-buildroot container: Ubuntu 22.04, SDK mounted at /home/luckfox-pico).
# Buildroot's output/host has /home/luckfox-pico paths baked in, so the
# SDK must always be built at that path.
FROM ubuntu:22.04

ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
        git ssh make gcc gcc-multilib g++-multilib g++ gawk texinfo libssl-dev \
        bison flex fakeroot cmake unzip gperf autoconf automake libtool \
        device-tree-compiler libncurses5-dev pkg-config bc python-is-python3 \
        python3 openssl vim file cpio rsync wget curl ca-certificates \
        patch xz-utils bzip2 sudo locales tzdata \
    && rm -rf /var/lib/apt/lists/* \
    && locale-gen en_US.UTF-8

ARG UID=1000
ARG GID=1000
RUN groupadd -g ${GID} builder && useradd -m -u ${UID} -g ${GID} -d /builder builder
ENV LANG=en_US.UTF-8 HOME=/builder
USER builder
WORKDIR /home/luckfox-pico
