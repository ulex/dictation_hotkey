//! HTTPS upload. Stream multipart framing and the already-compressed FLAC file.
use crate::{
    diagnostics::{BatchPhase, BatchTimingLog},
    session::MAX_TRANSCRIPT_BYTES,
    spool, wire,
};
use std::{
    future::Future,
    io,
    path::Path,
    sync::{
        atomic::{AtomicBool, Ordering},
        Arc,
    },
    time::{Duration, Instant},
};
use tokio::io::AsyncReadExt;

pub(super) fn executor() -> io::Result<tokio::runtime::Runtime> {
    tokio::runtime::Builder::new_current_thread()
        .enable_all()
        .build()
}

// Dropping the future also interrupts stalled DNS, TLS and response reads.
pub(super) async fn interruptible<T>(
    cancelled: &AtomicBool,
    expired: impl Fn() -> bool,
    work: impl Future<Output = io::Result<T>>,
) -> io::Result<T> {
    tokio::pin!(work);
    loop {
        if cancelled.load(Ordering::Acquire) || expired() {
            return Err(io::Error::other("network operation cancelled or timed out"));
        }
        tokio::select! {
            result = &mut work => return result,
            _ = tokio::time::sleep(Duration::from_millis(50)) => (),
        }
    }
}

pub fn batch(
    recording: &Path,
    model: &str,
    api_key: &str,
    cancelled: Arc<AtomicBool>,
    measure: bool,
) -> io::Result<String> {
    if api_key.is_empty() || api_key.chars().any(char::is_control) {
        return Err(io::Error::other("invalid API key"));
    }
    let mut timings = BatchTimingLog::new(measure);
    executor()?.block_on(interruptible(&cancelled, || false, async {
        let file = tokio::fs::File::open(recording).await?;
        let size = file.metadata().await?.len();
        timings.set_audio_bytes(size);
        let boundary = format!("dh-{}", spool::random_name()?);
        let parts = wire::Multipart::new(&boundary, model, size)?;
        let body = io::Cursor::new(parts.prefix.into_bytes())
            .chain(file.take(size))
            .chain(io::Cursor::new(parts.suffix.into_bytes()));
        let client = reqwest::Client::builder()
            .redirect(reqwest::redirect::Policy::none())
            .connect_timeout(Duration::from_secs(15))
            .timeout(Duration::from_secs(180))
            .build()
            .map_err(|_| io::Error::other("HTTPS initialization failed"))?;
        let started = Instant::now();
        let mut reply = client
            .post("https://api.mistral.ai/v1/audio/transcriptions")
            .bearer_auth(api_key)
            .header(
                "Content-Type",
                format!("multipart/form-data; boundary={boundary}"),
            )
            .header("Content-Length", parts.total)
            .body(reqwest::Body::wrap_stream(
                tokio_util::io::ReaderStream::new(body),
            ))
            .send()
            .await
            .map_err(|_| io::Error::other("batch upload failed"))?;
        let mut bytes = Vec::new();
        while let Some(chunk) = reply
            .chunk()
            .await
            .map_err(|_| io::Error::other("batch download failed"))?
        {
            if bytes.len() + chunk.len() > MAX_TRANSCRIPT_BYTES + 65536 {
                return Err(io::Error::other("batch response exceeds limit"));
            }
            bytes.extend_from_slice(&chunk);
        }
        timings.record(BatchPhase::NetworkTotal, started.elapsed());
        if !reply.status().is_success() {
            return Err(io::Error::other(wire::batch_error(
                reply.status().as_u16().into(),
                model,
                size,
                &bytes,
            )));
        }
        let text = wire::batch_text(&bytes)?;
        timings.mark_succeeded();
        Ok(text)
    }))
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn cancel_does_not_wait_for_pending_read() {
        let stop = AtomicBool::new(true);
        let result: io::Result<()> =
            executor()
                .unwrap()
                .block_on(interruptible(&stop, || false, std::future::pending()));
        assert!(result.is_err());
    }
}
