# Preview renderer

The ZAAGBAKER synth and signal path, compiled from this code base without the editor, as a small
HTTP service in a container of its own.

    renderer/build.sh                       # builds zaagbaker-renderer:local
    docker run --rm -p 127.0.0.1:8080:8080 --read-only --cap-drop ALL zaagbaker-renderer:local

## API

| Request | Result |
| --- | --- |
| `POST /render` with a `.zgbkr` file as the body (at most 256 KiB) | `200 audio/wav`: the preview |
| `GET /selftest` | the preview of the first factory preset |
| `GET /health` | `200` |

    curl --data-binary @preset.zgbkr -D headers.txt -o preview.wav http://127.0.0.1:8080/render

The preview plays the preset's ideal note (F3 if it has none) at its recommended tempo (150 BPM if it
has none), over two bars: three beats held, two eighth notes, four beats held. Every note runs to
the next, and a new one starts on each beat line (a character is a sixteenth):

    BBBBBBBBBBBB|BB|BB|BBBBBBBBBBBBBBBB

The silence at the end is cut (what is under -54 dB), so the preview goes round cleanly when it is
played in a loop. 16-bit stereo, 44.1 kHz, peak at -1 dB. Response headers:

- `X-Ideal-Note`: the preset's ideal note (MIDI number), or `-1`
- `X-Recommended-Bpm`: the preset's recommended tempo (20..400), or `0`
- `X-Preview-Bpm`: the tempo the preview was played at
- `X-Preview-Ms`: the length
- `X-Peaks`: 160 bytes, base64: the shape of the sound, for drawing

A preset that cannot be previewed (damaged, silent, uses sample files, too slow) gives
`422` with `{"error": "..."}`.

The service has no authentication: keep it on a private network. Each request runs in its own
process, limited to 50 seconds of CPU, 60 seconds in all and 1 GiB of memory, three at a time.
