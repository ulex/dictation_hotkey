//! The shared realtime engine drives one reader and one writer on separate threads.
use crate::{
    protocol::{self, Event},
    realtime::{self, Transport},
    service::{executor, interruptible},
    wire,
};
use futures_util::{
    stream::{SplitSink, SplitStream},
    SinkExt, StreamExt,
};
use std::{
    future::Future,
    io,
    sync::{
        atomic::{AtomicBool, Ordering},
        mpsc::Receiver,
        Arc, Mutex,
    },
    time::{Duration, Instant},
};
use tokio_tungstenite::{
    connect_async_with_config,
    tungstenite::{client::IntoClientRequest, protocol::WebSocketConfig, Message},
    MaybeTlsStream, WebSocketStream,
};

type Socket = WebSocketStream<MaybeTlsStream<tokio::net::TcpStream>>;
struct Connection {
    reader: Mutex<SplitStream<Socket>>,
    writer: Mutex<SplitSink<Socket, Message>>,
    runtime: tokio::runtime::Runtime,
    cancelled: Arc<AtomicBool>,
    closed: AtomicBool,
    deadline: Mutex<Instant>,
}
impl Connection {
    fn wait<T>(&self, work: impl Future<Output = io::Result<T>>) -> io::Result<T> {
        self.runtime.block_on(interruptible(
            &self.cancelled,
            || {
                self.closed.load(Ordering::Acquire)
                    || Instant::now() >= *self.deadline.lock().unwrap()
            },
            work,
        ))
    }
}
impl Transport for Connection {
    type Watch = ();
    fn watch(self: &Arc<Self>, _: Arc<AtomicBool>, timeout: Duration) -> io::Result<()> {
        // The shared lifecycle advances from handshake to streaming to a short
        // final drain. Updating this also interrupts a reader already in wait().
        *self.deadline.lock().unwrap() = Instant::now() + timeout;
        Ok(())
    }
    fn close(&self) {
        self.closed.store(true, Ordering::Release);
    }
    fn send(&self, message: &str) -> io::Result<()> {
        let mut writer = self.writer.lock().unwrap();
        self.wait(async {
            writer
                .send(Message::text(message.to_owned()))
                .await
                .map_err(|_| io::Error::other("WebSocket send failed"))
        })
    }
    fn receive(&self) -> io::Result<Event> {
        let mut reader = self.reader.lock().unwrap();
        self.wait(async {
            loop {
                match reader.next().await {
                    Some(Ok(message @ (Message::Text(_) | Message::Binary(_)))) => {
                        return protocol::parse_event(&message.into_data())
                    }
                    Some(Ok(Message::Ping(_) | Message::Pong(_))) => (),
                    _ => return Err(io::Error::other("WebSocket receive failed")),
                }
            }
        })
    }
}

pub fn realtime(
    api_key: &str,
    model: &str,
    base: &str,
    audio: Receiver<Vec<u8>>,
    cancelled: Arc<AtomicBool>,
    delta: impl FnMut(String) -> io::Result<()> + Send + 'static,
) -> io::Result<()> {
    let (host, port, path) = wire::endpoint(base, model)?;
    let mut request = format!("wss://{host}:{port}{path}")
        .into_client_request()
        .map_err(|_| io::Error::other("invalid realtime URL"))?;
    let auth = format!("Bearer {api_key}")
        .parse()
        .map_err(|_| io::Error::other("invalid API key"))?;
    request.headers_mut().insert("Authorization", auth);
    let limits = WebSocketConfig::default()
        .max_message_size(Some(protocol::MAX_EVENT_BYTES))
        .max_frame_size(Some(protocol::MAX_EVENT_BYTES));
    let runtime = executor()?;
    let deadline = Instant::now() + Duration::from_secs(15);
    let socket = runtime.block_on(interruptible(
        &cancelled,
        || Instant::now() >= deadline,
        async {
            connect_async_with_config(request, Some(limits), true)
                .await
                .map(|(socket, _)| socket)
                .map_err(|_| io::Error::other("WebSocket connection failed"))
        },
    ))?;
    run(socket, runtime, cancelled, audio, delta)
}

fn run(
    socket: Socket,
    runtime: tokio::runtime::Runtime,
    cancelled: Arc<AtomicBool>,
    audio: Receiver<Vec<u8>>,
    delta: impl FnMut(String) -> io::Result<()> + Send + 'static,
) -> io::Result<()> {
    let (writer, reader) = socket.split();
    let connection = Arc::new(Connection {
        reader: Mutex::new(reader),
        writer: Mutex::new(writer),
        runtime,
        cancelled: cancelled.clone(),
        closed: AtomicBool::new(false),
        deadline: Mutex::new(Instant::now()),
    });
    realtime::stream(connection, audio, cancelled, delta)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{net::TcpListener, sync::mpsc};

    #[test]
    fn full_duplex_stream_with_loopback_provider() {
        let server = TcpListener::bind("127.0.0.1:0").unwrap();
        let address = server.local_addr().unwrap();
        let peer = std::thread::spawn(move || {
            let (tcp, _) = server.accept().unwrap();
            tcp.set_read_timeout(Some(Duration::from_secs(5))).unwrap();
            let mut socket = tokio_tungstenite::tungstenite::accept(tcp).unwrap();
            socket
                .send(Message::text(r#"{"type":"session.created"}"#))
                .unwrap();
            assert_eq!(
                socket.read().unwrap(),
                Message::text(protocol::session_update().to_string())
            );
            for _ in 0..20 {
                assert_eq!(
                    socket.read().unwrap(),
                    Message::text(wire::append(&[0; 3200]).unwrap())
                );
            }
            assert_eq!(
                socket.read().unwrap(),
                Message::text(wire::append(&[1, 2]).unwrap())
            );
            socket
                .send(Message::text(
                    r#"{"type":"transcription.text.delta","text":"Hello 🎤"}"#,
                ))
                .unwrap();
            assert_eq!(
                socket.read().unwrap(),
                Message::text(protocol::flush().to_string())
            );
            assert_eq!(
                socket.read().unwrap(),
                Message::text(protocol::end().to_string())
            );
            socket
                .send(Message::text(r#"{"type":"transcription.done"}"#))
                .unwrap();
        });
        let runtime = executor().unwrap();
        let (socket, _) = runtime
            .block_on(tokio_tungstenite::connect_async(format!("ws://{address}")))
            .unwrap();
        let (tx, rx) = mpsc::sync_channel(1);
        tx.send(vec![1, 2]).unwrap();
        drop(tx);
        let (send, received) = mpsc::channel();
        run(
            socket,
            runtime,
            Arc::new(AtomicBool::new(false)),
            rx,
            move |delta| {
                send.send(delta).unwrap();
                Ok(())
            },
        )
        .unwrap();
        peer.join().unwrap();
        assert_eq!(received.try_recv().unwrap(), "Hello 🎤");
    }
}
