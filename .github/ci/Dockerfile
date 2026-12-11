FROM ubuntu:24.04

LABEL org.opencontainers.image.source="https://github.com/flightlessmango/MangoHud"

ENV DEBIAN_FRONTEND=noninteractive TZ=Etc/UTC

COPY build_deps.sh /tmp/build_deps.sh
COPY .github/ci/install-deps.sh /tmp/install-deps.sh
RUN bash /tmp/install-deps.sh /tmp/build_deps.sh \
    && rm -rf /var/lib/apt/lists/* /tmp/build_deps.sh /tmp/install-deps.sh
