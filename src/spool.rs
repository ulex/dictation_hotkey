//! Incremental lossless FLAC spool, encoded while capture is running.
use crate::flac::Encoder;
use std::{
    fs::{self, File, OpenOptions},
    io,
    path::{Path, PathBuf},
};

pub const SAMPLE_RATE: u32 = 16_000;
pub const MAX_SECONDS: u64 = 60 * 60;
pub const MAX_AUDIO_BYTES: u64 = MAX_SECONDS * SAMPLE_RATE as u64 * 2;

pub struct Spool {
    path: PathBuf,
    encoder: Option<Encoder<File>>,
    bytes: u64, // uncompressed PCM quota; compression must not extend recording duration
    encoded_bytes: u64,
}

impl Spool {
    pub fn create(directory: &Path) -> io::Result<Self> {
        fs::create_dir_all(directory)?;
        // The application's single-instance/session owner guarantees no other live spool.
        // Identifiable files here therefore came from a crashed prior run.
        if let Ok(entries) = fs::read_dir(directory) {
            for entry in entries.flatten() {
                let path = entry.path();
                let recognizable = path.file_name().and_then(|s| s.to_str()).is_some_and(|s| {
                    let token = s.strip_prefix("dh-").and_then(|s| {
                        s.strip_suffix(".flac")
                            .or_else(|| s.strip_suffix(".wav"))
                            .or_else(|| s.strip_suffix(".upload"))
                    });
                    token.is_some_and(|s| s.len() == 32 && s.bytes().all(|b| b.is_ascii_hexdigit()))
                });
                if recognizable {
                    fs::remove_file(path).map_err(|_| {
                        io::Error::other("unable to clean up a prior temporary recording")
                    })?;
                }
            }
        }
        // The kernel supplies cryptographically random bytes. Exclusive creation avoids collisions;
        // storing under per-user LOCALAPPDATA prevents the recording from roaming.
        for _ in 0..8 {
            let name = random_name()?;
            let path = directory.join(format!("dh-{name}.flac"));
            let mut options = OpenOptions::new();
            options.write(true).read(true).create_new(true);
            #[cfg(windows)]
            {
                use std::os::windows::fs::OpenOptionsExt;
                options.share_mode(0);
            }
            #[cfg(unix)]
            {
                use std::os::unix::fs::OpenOptionsExt;
                options.mode(0o600);
            }
            match options.open(&path) {
                Ok(file) => {
                    let encoder = match Encoder::new(file) {
                        Ok(encoder) => encoder,
                        Err(e) => {
                            let _ = fs::remove_file(&path);
                            return Err(e);
                        }
                    };
                    let encoded_bytes = encoder.len();
                    return Ok(Self {
                        path,
                        encoder: Some(encoder),
                        bytes: 0,
                        encoded_bytes,
                    });
                }
                Err(e) if e.kind() == io::ErrorKind::AlreadyExists => continue,
                Err(e) => return Err(e),
            }
        }
        Err(io::Error::new(
            io::ErrorKind::AlreadyExists,
            "cannot create spool",
        ))
    }

    pub fn append(&mut self, pcm: &[u8]) -> io::Result<()> {
        if !pcm.len().is_multiple_of(2) {
            return Err(io::Error::new(
                io::ErrorKind::InvalidInput,
                "PCM16 requires complete samples",
            ));
        }
        let next = self
            .bytes
            .checked_add(pcm.len() as u64)
            .ok_or_else(|| io::Error::new(io::ErrorKind::InvalidInput, "recording too large"))?;
        if next > MAX_AUDIO_BYTES {
            return Err(io::Error::new(
                io::ErrorKind::StorageFull,
                "one-hour recording quota reached",
            ));
        }
        let encoder = self
            .encoder
            .as_mut()
            .ok_or_else(|| io::Error::new(io::ErrorKind::BrokenPipe, "spool already closed"))?;
        encoder.append(pcm)?;
        self.encoded_bytes = encoder.len();
        self.bytes = next;
        Ok(())
    }

    pub fn finish(&mut self) -> io::Result<&Path> {
        if let Some(encoder) = self.encoder.as_mut() {
            encoder.finish()?;
            encoder.writer().sync_all()?;
            self.encoded_bytes = encoder.len();
            self.encoder.take(); // release exclusive share lock before batch opens for reading
        }
        Ok(&self.path)
    }

    /// Encoded bytes already written, excluding a pending partial PCM block.
    pub fn len(&self) -> u64 {
        self.encoded_bytes
    }

    pub fn is_empty(&self) -> bool {
        self.bytes == 0
    }
}

pub fn random_name() -> io::Result<String> {
    let mut token = [0u8; 16];
    random_token(&mut token)?;
    Ok(token.iter().map(|b| format!("{b:02x}")).collect())
}

// On Windows use the system's secure random generator (bcrypt, no bundled library).
#[cfg(windows)]
fn random_token(out: &mut [u8; 16]) -> io::Result<()> {
    #[link(name = "bcrypt")]
    extern "system" {
        fn BCryptGenRandom(algorithm: isize, buffer: *mut u8, count: u32, flags: u32) -> i32;
    }
    if unsafe { BCryptGenRandom(0, out.as_mut_ptr(), out.len() as u32, 2) } != 0 {
        return Err(io::Error::last_os_error());
    }
    Ok(())
}
#[cfg(not(windows))]
fn random_token(out: &mut [u8; 16]) -> io::Result<()> {
    use io::Read;
    File::open("/dev/urandom")?.read_exact(out)
}

impl Drop for Spool {
    fn drop(&mut self) {
        self.encoder.take();
        let _ = fs::remove_file(&self.path);
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn flac_header_and_cleanup() {
        let dir = std::env::temp_dir().join(format!("dh-spool-test-{}", std::process::id()));
        let path;
        {
            let mut spool = Spool::create(&dir).unwrap();
            assert!(spool.append(&[1]).is_err());
            spool.append(&[0x34, 0x12, 0, 0]).unwrap();
            path = spool.finish().unwrap().to_owned();
            assert!(spool.append(&[0, 0]).is_err());
            assert_eq!(spool.finish().unwrap(), path);
            assert_eq!(path.extension().unwrap(), "flac");
            assert_eq!(fs::metadata(&path).unwrap().len(), spool.len());
            let mut reader = claxon::FlacReader::open(&path).unwrap();
            assert_eq!(reader.streaminfo().samples, Some(2));
            assert_eq!(
                reader.samples().collect::<Result<Vec<_>, _>>().unwrap(),
                [0x1234, 0]
            );
        }
        assert!(!path.exists());
        fs::remove_dir(dir).unwrap();
    }
    #[test]
    fn crash_cleanup_only_identifiable_files() {
        let dir = std::env::temp_dir().join(format!("dh-cleanup-test-{}", std::process::id()));
        fs::create_dir_all(&dir).unwrap();
        let stale = dir.join("dh-0123456789abcdef0123456789abcdef.wav");
        fs::write(&stale, b"legacy audio fixture").unwrap();
        let compressed = dir.join("dh-0123456789abcdef0123456789abcdef.flac");
        fs::write(&compressed, b"audio fixture").unwrap();
        let upload = dir.join("dh-0123456789abcdef0123456789abcdef.upload");
        fs::write(&upload, b"multipart audio fixture").unwrap();
        fs::write(dir.join("other.upload"), b"not ours").unwrap();
        fs::write(dir.join("other.wav"), b"not ours").unwrap();
        fs::write(dir.join("other.flac"), b"not ours").unwrap();
        // A non-ASCII filename with a similar byte length must never panic or be removed.
        fs::write(dir.join("dh-😀😀😀😀😀😀😀😀.wav"), b"not ours").unwrap();
        let spool = Spool::create(&dir).unwrap();
        assert!(!stale.exists());
        assert!(!compressed.exists());
        assert!(!upload.exists());
        assert!(dir.join("other.upload").exists());
        assert!(dir.join("other.wav").exists());
        assert!(dir.join("other.flac").exists());
        drop(spool);
        fs::remove_dir_all(dir).unwrap();
    }
    #[test]
    #[ignore = "encodes a full simulated hour (115.2 MB of PCM), without a microphone"]
    fn long_recording_has_no_full_session_ram_buffer() {
        let dir = std::env::temp_dir().join(format!("dh-hour-test-{}", std::process::id()));
        let mut spool = Spool::create(&dir).unwrap();
        let chunk = [0u8; 3200];
        for _ in 0..36000 {
            spool.append(&chunk).unwrap();
        }
        assert!(spool.len() < MAX_AUDIO_BYTES / 100);
        assert!(spool.append(&[0, 0]).is_err());
        let path = spool.finish().unwrap().to_owned();
        assert_eq!(fs::metadata(&path).unwrap().len(), spool.len());
        let reader = claxon::FlacReader::open(&path).unwrap();
        assert_eq!(reader.streaminfo().samples, Some(MAX_AUDIO_BYTES / 2));
        eprintln!(
            "One simulated hour: {} PCM bytes -> {} FLAC bytes",
            MAX_AUDIO_BYTES,
            spool.len()
        );
        drop(reader);
        drop(spool);
        assert!(!path.exists());
        fs::remove_dir_all(dir).unwrap();
    }
    #[test]
    fn unfinished_recording_is_private_and_deleted_on_abort() {
        let dir = std::env::temp_dir().join(random_name().unwrap());
        let mut spool = Spool::create(&dir).unwrap();
        let path = spool.path.clone();
        spool.append(&[0; 3200]).unwrap();
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            assert_eq!(
                fs::metadata(&path).unwrap().permissions().mode() & 0o777,
                0o600
            );
        }
        drop(spool);
        assert!(!path.exists());
        fs::remove_dir(dir).unwrap();
    }

    #[test]
    fn quota_never_grows_past_limit() {
        let dir = std::env::temp_dir().join(format!("dh-spool-quota-{}", std::process::id()));
        let mut spool = Spool::create(&dir).unwrap();
        spool.bytes = MAX_AUDIO_BYTES;
        assert!(spool.append(&[0, 0]).is_err());
        drop(spool);
        fs::remove_dir(dir).unwrap();
    }
}
