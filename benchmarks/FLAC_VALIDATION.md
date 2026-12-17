# Incremental FLAC validation

Local validation on Debian 13 x86_64 with Rust 1.99.0. No microphone, desktop input,
API key or paid service calls were used. These are synthetic checks, not measured
compression ratios or transcription accuracy for real microphone speech.

## Design

- Capture and realtime WebSocket audio remain PCM16 mono at 16 kHz.
- The session worker feeds a pure-Rust `flacenc` encoder, with default crate
  features disabled. Fast fixed predictors, constant and verbatim modes are used;
  expensive LPC searches and parallel encoder workers are disabled.
- Each 4096-sample (256 ms) frame is serialized directly to the private temporary
  file and discarded. There is no recording-sized PCM or compressed-frame buffer.
- Stop encodes at most one remaining partial frame, writes the 34-byte STREAMINFO
  block (including an incrementally accumulated MD5), syncs and closes the file.
  There is no full-file conversion or checksum reread.
- The one-hour cap is still based on uncompressed PCM, not compressed file size.
  A separate encoded-file cap allows small verbatim overhead for incompressible
  signals. macOS additionally stages a bounded multipart copy of the FLAC.
- Batch/fallback multipart uploads use `recording.flac`, `audio/flac`. There is no
  automatic retry on rejection and no extra WAV conversion/upload fallback.

## Results

`cargo test --locked`: 48 tests passed, with the one-hour simulation and the
synthetic benchmark ignored by default. Tests use an independent `claxon` decoder
(dev dependency only) for exact PCM round trips. Coverage includes empty/tiny
recordings, 1-sample final frames, capture chunks crossing FLAC boundaries, full
PCM16 range, noise, metadata/checksum, frame writes before Stop, bounded pending
PCM, encoded/PCM quotas, injected frame/tail/metadata write failures, multipart
framing, private permissions and abort/crash cleanup (including old WAV files).

Linux and Windows-target Clippy passed with warnings denied. The private-bus
Linux portal and GNOME companion tests also passed.

Locked release builds passed for Linux x86_64 and Windows x86_64 MSVC (via
`cargo-xwin`). The Windows cross-toolchain emits missing-PDB warnings; linking
succeeds. macOS requires validation on a Mac with Xcode Command Line Tools.

### Executable size

Same toolchain and release profile, before versus after the FLAC change:

| Target | Before | After | Increase |
| --- | ---: | ---: | ---: |
| Linux x86_64 | 2,867,088 bytes | 3,081,184 bytes | 214,096 bytes (209 KiB) |
| Windows x86_64 | 524,800 bytes | 734,720 bytes | 209,920 bytes (205 KiB) |

No new runtime codec installation, shared library or executable is required.

### Encoding benchmark

Command:

```sh
cargo test --release --locked --test flac_spool synthetic_compression -- --ignored --nocapture
```

Each input is 120 seconds / 3,840,000 PCM bytes. Encoding timings exclude synthetic
signal generation. Finalization includes the last frame, metadata update and
file sync on this machine's temporary filesystem; real disk latency can differ.

| Synthetic input | FLAC bytes | Size / PCM | Total append/encode | Longest append | Finalization |
| --- | ---: | ---: | ---: | ---: | ---: |
| Silence | 5,544 | 0.1% | 46.72 ms | 0.16 ms | 0.08 ms |
| Harmonics + low noise | 2,574,700 | 67.0% | 274.48 ms | 0.79 ms | 0.47 ms |
| Full-range random noise | 3,844,606 | 100.1% | 103.54 ms | 0.28 ms | 0.19 ms |

This confirms ample encoding headroom locally, not a guaranteed ratio on speech.
Full-range noise demonstrates the expected slight expansion with lossless
compression rather than silently dropping samples or exceeding the quota.

The full simulated hour also passed:

```sh
cargo test --release --locked --lib long_recording -- --ignored --nocapture
```

115,200,000 PCM bytes of silence became 180,685 FLAC bytes, with the one-hour
sample count preserved and the temporary file deleted. The test completed in
about 1.42 seconds without a recording-sized allocation.

## Remaining manual checks

- Record representative speech on Windows, macOS and Linux; compare compression,
  CPU usage, stop-to-result timing and capture overflow behavior on slower hosts.
- With explicit approval for network/billing, verify authenticated FLAC batch
  transcription and realtime-to-batch fallback against Mistral. Confirm normal
  Unicode output and Copy Last Text behavior after partial realtime insertion.
- Verify target-specific packaging and real file sync behavior, especially on
  macOS; the macOS multipart staging step still happens after Stop, but copies
  only the already-compressed file.
