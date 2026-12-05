# The preview renderer: the ZAAGBAKER synth from this code base, behind a small HTTP API.
# The build context is assembled by build.sh (the plugin source, the render tool and the VST3 SDK).
FROM debian:bookworm-slim AS build
RUN apt-get update \
 && apt-get install -y --no-install-recommends ca-certificates cmake g++ make python3 \
 && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY . .
RUN cmake -S . -B /build -DCMAKE_BUILD_TYPE=Release \
      -DVST3SDK_DIR=/src/vst3sdk -DZAAGBAKER_RENDER_ONLY=ON \
      -DZAAGBAKER_WAVETABLES_FILE=/src/wavetables.bin \
 && cmake --build /build --target zaagbaker_render -j "$(nproc)" \
 && strip /build/zaagbaker_render

# Nothing but the one static binary: no shell, no libraries, no files.
FROM scratch
COPY --from=build /build/zaagbaker_render /zaagbaker-render
USER 65534:65534
EXPOSE 8080
HEALTHCHECK --interval=30s --timeout=10s --retries=5 CMD ["/zaagbaker-render", "--health", "8080"]
ENTRYPOINT ["/zaagbaker-render"]
CMD ["--serve", "8080"]
