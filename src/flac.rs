//! Bounded, frame-at-a-time FLAC encoding. Never retain a recording-sized Stream.
use crate::spool::{MAX_AUDIO_BYTES, SAMPLE_RATE};
use flacenc::{
    bitsink::MemSink,
    component::{BitRepr, StreamInfo},
    config,
    error::{Verified, Verify},
    source::{Context, Fill, FrameBuf},
};
use std::io::{self, Seek, SeekFrom, Write};

// 256 ms at 16 kHz. Only this much PCM can remain to encode at Stop.
pub(crate) const BLOCK_SAMPLES: usize = 4096;
const BLOCK_BYTES: usize = BLOCK_SAMPLES * 2;
// Marker + metadata-block header + STREAMINFO.
const HEADER_BYTES: u64 = 42;
// Verbatim FLAC can be slightly larger than PCM. Bound disk use even for noise.
pub(crate) const MAX_FILE_BYTES: u64 =
    MAX_AUDIO_BYTES + (MAX_AUDIO_BYTES / 2).div_ceil(BLOCK_SAMPLES as u64) * 64 + HEADER_BYTES;

pub(crate) struct Encoder<W> {
    writer: W,
    config: Verified<config::Encoder>,
    info: StreamInfo,
    context: Context,
    framebuf: FrameBuf,
    pending: Vec<u8>,
    sink: MemSink<u8>,
    frames: usize,
    bytes: u64,
    failed: bool,
    finished: bool,
}

impl<W: Write + Seek> Encoder<W> {
    pub(crate) fn new(mut writer: W) -> io::Result<Self> {
        let mut config = config::Encoder::default();
        config.block_size = BLOCK_SAMPLES;
        // Fast fixed predictors, constant and verbatim coding. Avoid expensive
        // LPC searches; every mode is lossless, including the noise fallback.
        config.subframe_coding.use_lpc = false;
        let config = config
            .into_verified()
            .map_err(|_| io::Error::other("invalid FLAC encoder configuration"))?;
        let mut info = StreamInfo::new(SAMPLE_RATE as usize, 1, 16)
            .map_err(|_| io::Error::other("invalid FLAC audio format"))?;
        info.set_block_sizes(BLOCK_SAMPLES, BLOCK_SAMPLES)
            .map_err(|_| io::Error::other("invalid FLAC block size"))?;
        info.set_frame_sizes(0, 0)
            .map_err(|_| io::Error::other("invalid FLAC frame size"))?;
        let mut sink = MemSink::with_capacity(BLOCK_BYTES * 8 + 512);
        info.write(&mut sink)
            .map_err(|_| io::Error::other("FLAC metadata encoding failed"))?;
        writer.write_all(b"fLaC\x80\x00\x00\x22")?; // last metadata block, 34 bytes
        writer.write_all(sink.as_slice())?;
        Ok(Self {
            writer,
            config,
            info,
            context: Context::new(16, 1),
            framebuf: FrameBuf::with_size(1, BLOCK_SAMPLES)
                .map_err(|_| io::Error::other("invalid FLAC frame buffer"))?,
            pending: Vec::with_capacity(BLOCK_BYTES),
            sink,
            frames: 0,
            bytes: HEADER_BYTES,
            failed: false,
            finished: false,
        })
    }

    pub(crate) fn append(&mut self, pcm: &[u8]) -> io::Result<()> {
        self.check_open()?;
        if !pcm.len().is_multiple_of(2) {
            return Err(io::Error::new(
                io::ErrorKind::InvalidInput,
                "PCM16 requires complete samples",
            ));
        }
        let result = (|| {
            let mut pcm = pcm;
            while !pcm.is_empty() {
                let count = pcm.len().min(BLOCK_BYTES - self.pending.len());
                self.pending.extend_from_slice(&pcm[..count]);
                pcm = &pcm[count..];
                if self.pending.len() == BLOCK_BYTES {
                    self.write_frame()?;
                }
            }
            Ok(())
        })();
        self.failed = result.is_err();
        result
    }

    fn write_frame(&mut self) -> io::Result<()> {
        if self.pending.is_empty() {
            return Ok(());
        }
        self.framebuf
            .fill_le_bytes(&self.pending, 2)
            .map_err(|_| io::Error::other("FLAC sample conversion failed"))?;
        let frame =
            flacenc::encode_fixed_size_frame(&self.config, &self.framebuf, self.frames, &self.info)
                .map_err(|_| io::Error::other("FLAC frame encoding failed"))?;
        self.sink.clear();
        frame
            .write(&mut self.sink)
            .map_err(|_| io::Error::other("FLAC frame serialization failed"))?;
        let bytes = self.sink.as_slice();
        let next = self.bytes + bytes.len() as u64;
        if next > MAX_FILE_BYTES {
            return Err(io::Error::new(
                io::ErrorKind::StorageFull,
                "compressed recording exceeds disk quota",
            ));
        }
        self.writer.write_all(bytes)?;
        self.info.update_frame_info(&frame);
        if self.frames == 0 {
            self.info
                .set_frame_sizes(bytes.len(), bytes.len())
                .map_err(|_| io::Error::other("invalid FLAC frame size"))?;
        }
        // Fixed-block streams advertise the nominal size, excluding the short
        // final frame (which can even contain just one sample). No padding.
        self.info
            .set_block_sizes(BLOCK_SAMPLES, BLOCK_SAMPLES)
            .map_err(|_| io::Error::other("invalid FLAC block size"))?;
        self.context
            .fill_le_bytes(&self.pending, 2)
            .map_err(|_| io::Error::other("FLAC checksum update failed"))?;
        self.bytes = next;
        self.frames += 1;
        self.pending.clear();
        Ok(())
    }

    pub(crate) fn finish(&mut self) -> io::Result<()> {
        if self.finished {
            return Ok(());
        }
        self.check_open()?;
        let result = (|| {
            self.write_frame()?;
            self.info.set_md5_digest(&self.context.md5_digest());
            self.sink.clear();
            self.info
                .write(&mut self.sink)
                .map_err(|_| io::Error::other("FLAC metadata encoding failed"))?;
            // Only 34 bytes are rewritten; never reread/re-encode the recording.
            self.writer.seek(SeekFrom::Start(8))?;
            self.writer.write_all(self.sink.as_slice())?;
            self.writer.flush()
        })();
        self.failed = result.is_err();
        self.finished = result.is_ok();
        result
    }

    fn check_open(&self) -> io::Result<()> {
        if self.failed || self.finished {
            return Err(io::Error::new(
                io::ErrorKind::BrokenPipe,
                "FLAC encoder is closed or failed",
            ));
        }
        Ok(())
    }

    pub(crate) fn len(&self) -> u64 {
        self.bytes
    }

    pub(crate) fn writer(&self) -> &W {
        &self.writer
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Cursor;

    fn roundtrip(samples: &[i16], chunk_samples: usize) -> Vec<u8> {
        let mut encoder = Encoder::new(Cursor::new(Vec::new())).unwrap();
        let pcm: Vec<u8> = samples.iter().flat_map(|s| s.to_le_bytes()).collect();
        for chunk in pcm.chunks(chunk_samples * 2) {
            encoder.append(chunk).unwrap();
            assert!(encoder.pending.len() < BLOCK_BYTES);
        }
        let before = encoder.frames;
        encoder.finish().unwrap();
        assert!(
            encoder.frames <= before + 1,
            "Stop encodes at most one frame"
        );
        let bytes = encoder.writer.into_inner();
        let mut reader = claxon::FlacReader::new(Cursor::new(&bytes)).unwrap();
        let info = reader.streaminfo();
        assert_eq!(info.sample_rate, SAMPLE_RATE);
        assert_eq!(info.channels, 1);
        assert_eq!(info.bits_per_sample, 16);
        assert_eq!(info.samples.unwrap_or(0), samples.len() as u64);
        let decoded: Vec<i32> = reader.samples().collect::<Result<_, _>>().unwrap();
        assert_eq!(
            decoded,
            samples.iter().map(|&s| i32::from(s)).collect::<Vec<_>>()
        );
        bytes
    }

    #[test]
    fn lossless_empty_tiny_and_partial_final_frames() {
        for count in [0, 1, 2, 15, 16, 31, 4095, 4096, 4097, 8191, 8192, 8193] {
            let samples: Vec<i16> = (0..count)
                .map(|i| [i16::MIN, i16::MAX, -1, 0, 1, 1234][i % 6])
                .collect();
            roundtrip(&samples, 1600);
        }
        let bytes = roundtrip(&[0x1234, 0], 1);
        // hashlib.md5(bytes.fromhex("34120000")): independent known checksum.
        assert_eq!(
            &bytes[26..42],
            &[
                0xf9, 0x6c, 0xe5, 0x60, 0xc9, 0xe3, 0x01, 0x8a, 0xa9, 0x2a, 0x6c, 0xb7, 0xdd, 0xb8,
                0xa2, 0xf3
            ]
        );
    }

    #[test]
    fn lossless_noise_and_signal_with_arbitrary_capture_boundaries() {
        let mut state = 0x12345678u32;
        let noise: Vec<i16> = (0..32_017)
            .map(|_| {
                state ^= state << 13;
                state ^= state >> 17;
                state ^= state << 5;
                state as i16
            })
            .collect();
        for chunk in [1, 73, 1600, 4096, 8193] {
            roundtrip(&noise, chunk);
        }
        let signal: Vec<i16> = (0..32_017).map(|i| ((i % 200) as i16 - 100) * 64).collect();
        let encoded = roundtrip(&signal, 1600);
        assert!(
            encoded.len() < signal.len(),
            "compress correlated synthetic audio by >50%"
        );
    }

    #[test]
    fn frames_reach_writer_during_recording_and_finish_only_updates_metadata() {
        let mut encoder = Encoder::new(Cursor::new(Vec::new())).unwrap();
        assert!(encoder.append(&[1]).is_err());
        encoder.append(&vec![0; BLOCK_BYTES * 3]).unwrap();
        assert_eq!(encoder.frames, 3);
        assert_eq!(encoder.pending.len(), 0);
        let before = encoder.writer.get_ref().clone();
        assert!(before.len() > HEADER_BYTES as usize);
        encoder.finish().unwrap();
        assert_eq!(&encoder.writer.get_ref()[42..], &before[42..]);
        assert_eq!(encoder.writer.get_ref().len(), before.len());
        encoder.finish().unwrap();
        assert!(encoder.append(&[0, 0]).is_err());
    }

    #[test]
    fn encoded_disk_quota_is_checked_before_writing_a_frame() {
        let mut encoder = Encoder::new(Cursor::new(Vec::new())).unwrap();
        encoder.bytes = MAX_FILE_BYTES;
        assert_eq!(
            encoder.append(&vec![0; BLOCK_BYTES]).unwrap_err().kind(),
            io::ErrorKind::StorageFull
        );
        assert_eq!(encoder.writer.get_ref().len(), HEADER_BYTES as usize);
        assert!(encoder.finish().is_err());
    }

    struct FailingWriter {
        inner: Cursor<Vec<u8>>,
        remaining: Option<usize>,
    }
    impl Write for FailingWriter {
        fn write(&mut self, bytes: &[u8]) -> io::Result<usize> {
            if let Some(remaining) = &mut self.remaining {
                if *remaining == 0 {
                    return Err(io::Error::other("injected disk failure"));
                }
                let count = bytes.len().min(*remaining);
                *remaining -= count;
                self.inner.write(&bytes[..count])
            } else {
                self.inner.write(bytes)
            }
        }
        fn flush(&mut self) -> io::Result<()> {
            Ok(())
        }
    }
    impl Seek for FailingWriter {
        fn seek(&mut self, pos: SeekFrom) -> io::Result<u64> {
            self.inner.seek(pos)
        }
    }

    #[test]
    fn write_failures_poison_the_encoder_instead_of_retrying_a_partial_frame() {
        for phase in ["frame", "tail", "metadata"] {
            let mut encoder = Encoder::new(FailingWriter {
                inner: Cursor::new(Vec::new()),
                remaining: None,
            })
            .unwrap();
            if phase == "metadata" {
                encoder.append(&vec![0; BLOCK_BYTES]).unwrap();
            }
            // Fail after a partial frame/header write, not just before it.
            encoder.writer.remaining = Some(5);
            if phase == "frame" {
                assert!(encoder.append(&vec![0; BLOCK_BYTES]).is_err());
            } else {
                if phase == "tail" {
                    encoder.append(&[0, 0]).unwrap();
                }
                assert!(encoder.finish().is_err());
            }
            encoder.writer.remaining = None;
            assert!(encoder.append(&[0, 0]).is_err());
            assert!(encoder.finish().is_err());
        }
    }
}
