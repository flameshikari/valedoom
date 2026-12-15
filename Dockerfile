ARG BUN_VERSION=1.4.4
ARG JS_RUNTIME=bun

FROM oven/bun:${BUN_VERSION}-slim AS bun-deps
WORKDIR /deps
COPY src/web/package.json src/web/bun.lock ./
RUN --mount=type=cache,target=/root/.bun/install/cache \
    bun install --frozen-lockfile --production --ignore-scripts

FROM node:22-bookworm-slim AS npm-deps
WORKDIR /deps
COPY src/web/package.json ./
RUN --mount=type=cache,target=/root/.npm \
    npm install --package-lock=false --omit=dev --ignore-scripts --no-audit --no-fund --prefer-offline

FROM ${JS_RUNTIME}-deps AS web-deps

FROM debian:bookworm-slim AS base
WORKDIR /src
RUN apt-get update && apt-get install -y --no-install-recommends \
        ca-certificates curl libc6-i386 python3 xz-utils clang lld patch \
    && rm -rf /var/lib/apt/lists/*

FROM base AS engine
COPY opengp5/release/setup-toolchain.sh opengp5/release/
# Use Arm's download origin directly. The upstream script checks both SHA-256 digests.
RUN sed -i 's|https://developer.arm.com/-/media/|https://armkeil.blob.core.windows.net/developer/|' opengp5/release/setup-toolchain.sh \
    && opengp5/release/setup-toolchain.sh
COPY opengp5/platform/ opengp5/platform/
COPY opengp5/tools/ opengp5/tools/
COPY tools/build_web.py tools/web_assets.py tools/wad_assets.py tools/game_audio.py tools/demo_routes.py tools/sample_bank.py tools/
COPY tools/patches/boot-display.patch tools/patches/audio-link.patch tools/patches/tuner-display.patch tools/patches/
COPY firmware.json ./
COPY nds32/ nds32/
COPY dsp/ dsp/
COPY src/web/builder/titles.json src/web/builder/
COPY src/web/emulator/preview.c src/web/emulator/
RUN python3 tools/build_web.py --engine-only

FROM scratch AS gm-source
ADD --checksum=sha256:9575028c7a1f589f5770fccc8cff2734566af40cd26ed836944e9a5152688cfe \
    https://raw.githubusercontent.com/mrbumpy409/GeneralUser-GS/684543d5e5efaef08d02be50dcda8d552478fa60/GeneralUser-GS.sf2 /gm.sf2

FROM base AS generaluser
RUN apt-get update && apt-get install -y --no-install-recommends libfluidsynth3
COPY --from=gm-source /gm.sf2 /tmp/gm.sf2
COPY tools/generaluser.py tools/
RUN python3 tools/generaluser.py /tmp/gm.sf2 /generaluser.dat

FROM engine AS builder
COPY opengp5/LICENSE opengp5/
COPY opengp5/docs/ opengp5/docs/
COPY tools/patches/web-midi.patch tools/patches/
COPY LICENSE ./
COPY licenses/*.txt licenses/
COPY src/web/ src/web/
COPY --from=generaluser /generaluser.dat src/web/public/generaluser.dat
ARG JS_RUNTIME
RUN --mount=from=web-deps,source=/deps/node_modules,target=/src/src/web/node_modules \
    --mount=from=web-deps,source=/usr/local/bin,target=/usr/local/bin \
    python3 tools/build_web.py --reuse-engine --runtime "$JS_RUNTIME"

FROM scratch AS site
COPY --from=builder /src/build/web/ /

FROM scratch AS test-site
COPY --from=site / /web/
COPY --from=builder /src/build/web-source/ /web-source/

FROM golang:1.27.4-bookworm AS go-tools
WORKDIR /src/src/desktop
COPY src/desktop/go.mod src/desktop/go.sum ./
RUN go mod download

FROM base AS packages
ENV PATH="/usr/local/go/bin:${PATH}" GOPATH=/go
COPY firmware.json ./
COPY src/web/public/assets/images/favicon.png src/web/public/assets/images/
COPY src/desktop/ src/desktop/
ARG PORTABLE_TARGETS
RUN --mount=from=go-tools,source=/usr/local/go,target=/usr/local/go \
    --mount=from=go-tools,source=/go/pkg/mod,target=/go/pkg/mod \
    --mount=from=builder,source=/src/build/web,target=/src/build/web \
    --mount=type=cache,target=/root/.cache/go-build \
    python3 src/desktop/package.py $PORTABLE_TARGETS

FROM scratch AS portable
COPY --from=packages /src/build/portable/ /

FROM oven/bun:${BUN_VERSION}-distroless AS server
WORKDIR /app
COPY --from=builder /src/build/web/ ./public/
COPY src/serve.mjs ./
USER 1000:1000
EXPOSE 10666
CMD ["serve.mjs"]
