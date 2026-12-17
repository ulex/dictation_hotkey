//! Synthetic, non-interactive checks. No microphone, credentials or desktop access.
use dictation_hotkey_native::{
    spool::{random_name, Spool, SAMPLE_RATE},
    wire::Multipart,
};
use std::{
    fs,
    time::{Duration, Instant},
};

#[test]
fn batch_multipart_contains_a_decodable_flac_recording() {
    let dir = std::env::temp_dir().join(random_name().unwrap());
    let mut spool = Spool::create(&dir).unwrap();
    let expected: Vec<i16> = (0..16003).map(|i| ((i % 200) as i16 - 100) * 64).collect();
    for chunk in expected.chunks(1600) {
        spool
            .append(
                &chunk
                    .iter()
                    .flat_map(|s| s.to_le_bytes())
                    .collect::<Vec<_>>(),
            )
            .unwrap();
    }
    let audio = fs::read(spool.finish().unwrap()).unwrap();
    let parts = Multipart::new("fixture-boundary", "model", audio.len() as u64).unwrap();
    assert!(parts
        .prefix
        .contains("filename=\"recording.flac\"\r\nContent-Type: audio/flac\r\n\r\n"));
    let body = [parts.prefix.as_bytes(), &audio, parts.suffix.as_bytes()].concat();
    assert_eq!(body.len(), parts.total as usize);
    let mut reader = claxon::FlacReader::new(&body[parts.prefix.len()..][..audio.len()]).unwrap();
    assert_eq!(
        reader.samples().collect::<Result<Vec<_>, _>>().unwrap(),
        expected.iter().map(|&s| i32::from(s)).collect::<Vec<_>>()
    );
    drop(spool);
    assert_eq!(fs::read_dir(&dir).unwrap().count(), 0);
    fs::remove_dir(dir).unwrap();
}

#[test]
#[ignore = "synthetic encoding benchmark; run in release mode with --nocapture"]
fn synthetic_compression_and_throughput() {
    const SECONDS: usize = 120;
    for kind in ["silence", "voiced-synthetic", "full-range-noise"] {
        let dir = std::env::temp_dir().join(random_name().unwrap());
        let mut spool = Spool::create(&dir).unwrap();
        let mut state = 0x12345678u32;
        let mut encoding = Duration::ZERO;
        let mut longest_append = Duration::ZERO;
        for start in (0..SECONDS * SAMPLE_RATE as usize).step_by(1600) {
            let mut pcm = [0u8; 3200];
            for i in 0..1600 {
                state ^= state << 13;
                state ^= state >> 17;
                state ^= state << 5;
                let sample = match kind {
                    "silence" => 0,
                    "voiced-synthetic" => {
                        let t = (start + i) as f64 / f64::from(SAMPLE_RATE);
                        let voice = (t * 150.0 * std::f64::consts::TAU).sin() * 6000.0
                            + (t * 300.0 * std::f64::consts::TAU).sin() * 2000.0;
                        voice as i16 + (state as i16 / 128)
                    }
                    _ => state as i16,
                };
                pcm[i * 2..i * 2 + 2].copy_from_slice(&sample.to_le_bytes());
            }
            let started = Instant::now();
            spool.append(&pcm).unwrap();
            let elapsed = started.elapsed();
            encoding += elapsed;
            longest_append = longest_append.max(elapsed);
        }
        let started = Instant::now();
        spool.finish().unwrap();
        let finalizing = started.elapsed();
        let pcm_bytes = SECONDS as u64 * u64::from(SAMPLE_RATE) * 2;
        eprintln!("{kind}: seconds={SECONDS} pcm_bytes={pcm_bytes} flac_bytes={} size_percent={:.1} encode_ms={:.2} max_append_ms={:.2} finish_ms={:.2}",
            spool.len(), 100.0 * spool.len() as f64 / pcm_bytes as f64,
            encoding.as_secs_f64() * 1000.0, longest_append.as_secs_f64() * 1000.0,
            finalizing.as_secs_f64() * 1000.0);
        drop(spool);
        fs::remove_dir(dir).unwrap();
    }
}
