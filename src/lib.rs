//! Shared dictation core with native Windows, macOS and Linux adapters.
#[cfg(windows)]
pub mod audio;
pub mod bounded;
#[cfg(windows)]
pub mod clipboard;
pub mod config;
pub mod diagnostics;
mod flac;
pub mod hotkey;
#[cfg(windows)]
pub mod logs_ui;
#[cfg(windows)]
pub mod network_handle;
#[cfg(windows)]
pub mod output;
#[cfg(windows)]
pub mod overlay;
#[cfg(windows)]
pub mod paths;
pub mod protocol;
#[cfg(any(windows, target_os = "macos", target_os = "linux"))]
pub mod runtime;
#[cfg(windows)]
pub mod service;
#[cfg(windows)]
pub mod service_ws;
pub mod session;
#[cfg(windows)]
pub mod settings_ui;
pub mod spool;
#[cfg(windows)]
pub mod startup;
#[cfg(windows)]
mod ui;
#[cfg(windows)]
mod ui_font;
pub mod wire;

#[cfg(any(target_os = "macos", target_os = "linux"))]
#[path = "platform/unix/audio.rs"]
pub mod audio;
#[cfg(any(target_os = "macos", target_os = "linux"))]
#[path = "platform/unix/app.rs"]
pub mod unix_app;
#[cfg(any(target_os = "macos", target_os = "linux"))]
#[path = "platform/unix/bridge.rs"]
mod unix_bridge;

#[cfg(target_os = "linux")]
#[path = "platform/linux/paths.rs"]
pub mod paths;
#[cfg(target_os = "linux")]
#[path = "platform/linux/service.rs"]
pub mod service;
#[cfg(target_os = "linux")]
#[path = "platform/linux/service_ws.rs"]
pub mod service_ws;

#[cfg(target_os = "macos")]
#[path = "platform/macos/paths.rs"]
pub mod paths;

#[cfg(target_os = "macos")]
#[path = "platform/macos/service.rs"]
pub mod service;

#[cfg(target_os = "macos")]
#[path = "platform/macos/service_ws.rs"]
pub mod service_ws;

#[cfg(target_os = "macos")]
pub use unix_app as macos_app;
#[cfg(target_os = "macos")]
use unix_bridge as macos_bridge;

#[cfg(any(windows, target_os = "macos", target_os = "linux", test))]
mod realtime;
