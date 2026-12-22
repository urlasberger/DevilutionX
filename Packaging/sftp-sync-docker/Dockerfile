# syntax=docker/dockerfile:1
FROM ubuntu:24.04 AS common
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
    ca-certificates cmake curl file gettext git make ninja-build perl pkg-config \
    python3 rsync smpq tar unzip wget xz-utils zip && rm -rf /var/lib/apt/lists/*
COPY sftp-sync-docker/run.sh /usr/local/bin/dvl-build
COPY sftp-sync-docker/build-ssh.sh /usr/local/bin/dvl-build-ssh
ENTRYPOINT ["bash", "/usr/local/bin/dvl-build"]

FROM common AS linux
RUN apt-get update && apt-get install -y --no-install-recommends \
    clang-format-18 gcc-14 g++-14 libbenchmark-dev libbz2-dev libgmock-dev libgtest-dev \
    libpng-dev libsdl2-dev libsdl2-image-dev libsodium-dev libssh2-1-dev \
    liblua5.4-dev zlib1g-dev openssh-server openssl python3-polib && rm -rf /var/lib/apt/lists/*

FROM common AS windows
ARG OPENSSL_VERSION=3.5.9
ARG LIBSSH2_VERSION=1.11.1
ARG DEPENDENCY_JOBS=4
RUN apt-get update && apt-get install -y --no-install-recommends \
    gcc-mingw-w64-x86-64-posix g++-mingw-w64-x86-64-posix \
    pkg-config-mingw-w64-x86-64 libz-mingw-w64-dev dpkg-dev \
    && rm -rf /var/lib/apt/lists/*
# Use the upstream project's SDL2/libsodium setup, not host installations.
COPY windows/mingw-prep.sh /tmp/mingw-prep64.sh
RUN cd /tmp && bash /tmp/mingw-prep64.sh && rm -rf /tmp/tmp-mingw-x86_64-w64-mingw32-prep /tmp/mingw-prep64.sh
RUN bash /usr/local/bin/dvl-build-ssh windows

FROM common AS android-sdk
ARG ACCEPT_ANDROID_SDK_LICENSES=no
ARG OPENSSL_VERSION=3.5.9
ARG LIBSSH2_VERSION=1.11.1
ARG DEPENDENCY_JOBS=4
ENV ANDROID_HOME=/opt/android-sdk \
    ANDROID_SDK_ROOT=/opt/android-sdk \
    ANDROID_NDK_HOME=/opt/android-sdk/ndk/29.0.14206865 \
    ANDROID_NDK_ROOT=/opt/android-sdk/ndk/29.0.14206865 \
    JAVA_HOME=/usr/lib/jvm/java-17-openjdk-amd64
RUN apt-get update && apt-get install -y --no-install-recommends \
    openjdk-17-jdk-headless && rm -rf /var/lib/apt/lists/*
# This is an explicit opt-in by the person building the image.
RUN test "$ACCEPT_ANDROID_SDK_LICENSES" = yes || \
    (echo 'Android SDK licenses must be accepted explicitly; see README.md' >&2; exit 1)
RUN mkdir -p "$ANDROID_HOME/cmdline-tools" && \
    curl -fL --retry 3 https://dl.google.com/android/repository/commandlinetools-linux-13114758_latest.zip -o /tmp/android-tools.zip && \
    unzip -q /tmp/android-tools.zip -d "$ANDROID_HOME/cmdline-tools" && \
    mv "$ANDROID_HOME/cmdline-tools/cmdline-tools" "$ANDROID_HOME/cmdline-tools/latest" && \
    rm /tmp/android-tools.zip
ENV PATH=/opt/android-sdk/cmdline-tools/latest/bin:/opt/android-sdk/platform-tools:/opt/android-sdk/cmake/3.31.0/bin:$PATH
# The SDK manager, not the exit status of yes (SIGPIPE), decides success.
RUN yes | sdkmanager --sdk_root="$ANDROID_HOME" --licenses > /tmp/sdk-licenses.log && \
    sdkmanager --sdk_root="$ANDROID_HOME" "platform-tools" "platforms;android-35" \
      "build-tools;35.0.0" "ndk;29.0.14206865" "cmake;3.31.0" && rm /tmp/sdk-licenses.log
FROM android-sdk AS android
RUN bash /usr/local/bin/dvl-build-ssh android

FROM android-sdk AS android-arm32
RUN bash /usr/local/bin/dvl-build-ssh android-arm32
