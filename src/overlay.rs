//! Click-through taskbar badge. Only temporary notices need a timer.
use crate::ui::{self, w};
use std::{
    cell::Cell,
    mem::{size_of, zeroed},
    ptr::{null, null_mut},
};
use windows_sys::Win32::{
    Foundation::{HWND, LPARAM, LRESULT, RECT, WPARAM},
    Graphics::Gdi::*,
    System::LibraryLoader::GetModuleHandleW,
    UI::WindowsAndMessaging::*,
};

const HEIGHT: i32 = 32;
const PADDING: i32 = 16;
const ICON: i32 = 16;
const GAP: i32 = 8;
const HIDE_TIMER: usize = 2;

#[derive(Clone, Copy, PartialEq, Eq)]
enum Mode {
    Recording,
    Processing,
    Notice,
}
thread_local! { static MODE: Cell<Mode> = const { Cell::new(Mode::Notice) }; }

unsafe fn round_region(hwnd: HWND) {
    let mut rect: RECT = zeroed();
    GetClientRect(hwnd, &mut rect);
    let diameter = rect.bottom;
    let region = CreateRoundRectRgn(0, 0, rect.right + 1, rect.bottom + 1, diameter, diameter);
    if !region.is_null() && SetWindowRgn(hwnd, region, 1) == 0 {
        DeleteObject(region);
    }
    // Windows owns a successfully assigned region.
}

unsafe fn label(hwnd: HWND, dc: HDC, rect: &mut RECT, flags: DRAW_TEXT_FORMAT) {
    let font = ui::theme(hwnd)
        .map(|theme| match MODE.get() {
            Mode::Notice => theme.body_font(),
            _ => theme.heading_font(),
        })
        .unwrap_or_else(|| GetStockObject(DEFAULT_GUI_FONT));
    let previous = SelectObject(dc, font);
    let mut text = [0u16; 513];
    let count = GetWindowTextW(hwnd, text.as_mut_ptr(), text.len() as i32);
    DrawTextW(
        dc,
        text.as_ptr(),
        count,
        rect,
        DT_SINGLELINE | DT_NOPREFIX | flags,
    );
    SelectObject(dc, previous);
}

fn origin(info: &MONITORINFO, width: i32, height: i32) -> (i32, i32) {
    // Use the full monitor, not the work area: center *inside* the bottom taskbar.
    let screen = info.rcMonitor;
    let taskbar = screen.bottom - info.rcWork.bottom;
    let inset = if taskbar > 0 {
        ((taskbar - height) / 2).max(0)
    } else {
        height / 8 // Small bottom margin with an auto-hidden or side taskbar.
    };
    let x = screen.left + (screen.right - screen.left - width) / 2;
    (x, screen.bottom - height - inset)
}

unsafe fn position(hwnd: HWND, anchor: HWND) {
    let monitor = MonitorFromWindow(anchor, MONITOR_DEFAULTTOPRIMARY);
    let mut info: MONITORINFO = zeroed();
    info.cbSize = size_of::<MONITORINFO>() as u32;
    if GetMonitorInfoW(monitor, &mut info) == 0 {
        return;
    }
    let dc = GetDC(hwnd);
    let mut text = RECT::default();
    label(hwnd, dc, &mut text, DT_CALCRECT);
    ReleaseDC(hwnd, dc);
    let icon_space = if MODE.get() == Mode::Recording {
        ICON + GAP
    } else {
        0
    };
    let width = (text.right + ui::scale(hwnd, 2 * PADDING + icon_space))
        .min(ui::scale(hwnd, 480))
        .min(info.rcMonitor.right - info.rcMonitor.left);
    let height = ui::scale(hwnd, HEIGHT);
    let (x, y) = origin(&info, width, height);
    let mut current: RECT = zeroed();
    let have_current = GetWindowRect(hwnd, &mut current) != 0;
    let same_position = have_current && current.left == x && current.top == y;
    let same_size = have_current
        && current.right - current.left == width
        && current.bottom - current.top == height;
    let mut flags = SWP_NOACTIVATE;
    if same_position {
        flags |= SWP_NOMOVE;
    }
    if same_size {
        flags |= SWP_NOSIZE;
    }
    SetWindowPos(hwnd, HWND_TOPMOST, x, y, width, height, flags);
}
unsafe extern "system" fn proc(hwnd: HWND, msg: u32, wp: WPARAM, lp: LPARAM) -> LRESULT {
    match msg {
        WM_MOUSEACTIVATE => MA_NOACTIVATE as LRESULT,
        WM_NCHITTEST => HTTRANSPARENT as LRESULT,
        // A notice timer may already be queued when a new recording starts.
        WM_TIMER if wp == HIDE_TIMER && MODE.get() == Mode::Notice => {
            ShowWindow(hwnd, SW_HIDE);
            KillTimer(hwnd, HIDE_TIMER);
            0
        }
        WM_DPICHANGED => {
            ui::dpi_changed(hwnd, lp);
            position(hwnd, hwnd);
            round_region(hwnd);
            0
        }
        WM_DISPLAYCHANGE | WM_SETTINGCHANGE => {
            set_opacity(hwnd);
            position(hwnd, hwnd);
            InvalidateRect(hwnd, null(), 0);
            0
        }
        WM_SIZE => {
            round_region(hwnd);
            0
        }
        WM_ERASEBKGND => 1,
        WM_PAINT => {
            let mut paint: PAINTSTRUCT = zeroed();
            let paint_dc = BeginPaint(hwnd, &mut paint);
            let mut rect: RECT = zeroed();
            GetClientRect(hwnd, &mut rect);
            let client_width = rect.right - rect.left;
            let client_height = rect.bottom - rect.top;
            let memory_dc = CreateCompatibleDC(paint_dc);
            let bitmap = CreateCompatibleBitmap(
                paint_dc,
                (rect.right - rect.left).max(1),
                (rect.bottom - rect.top).max(1),
            );
            let buffered = !memory_dc.is_null() && !bitmap.is_null();
            let old_bitmap = if buffered {
                SelectObject(memory_dc, bitmap)
            } else {
                null_mut()
            };
            let dc = if buffered { memory_dc } else { paint_dc };
            let contrast = ui::high_contrast();
            let brush = CreateSolidBrush(if contrast {
                GetSysColor(COLOR_WINDOW)
            } else {
                0x001C1919
            });
            FillRect(dc, &rect, brush);
            DeleteObject(brush);
            SetBkMode(dc, TRANSPARENT as i32);
            SetTextColor(
                dc,
                if contrast {
                    GetSysColor(COLOR_WINDOWTEXT)
                } else {
                    0x00FFFFFF
                },
            );
            let padding = ui::scale(hwnd, PADDING);
            rect.left += padding;
            rect.right -= padding;
            if MODE.get() == Mode::Recording {
                // Reuse the smoothed ball asset instead of a jagged GDI ellipse.
                let size = ui::scale(hwnd, ICON);
                let icon = LoadImageW(
                    GetModuleHandleW(null()),
                    102usize as _,
                    IMAGE_ICON,
                    size,
                    size,
                    LR_DEFAULTCOLOR,
                );
                if !icon.is_null() {
                    DrawIconEx(
                        dc,
                        rect.left,
                        (rect.bottom - size) / 2,
                        icon,
                        size,
                        size,
                        0,
                        null_mut(),
                        DI_NORMAL,
                    );
                    DestroyIcon(icon);
                }
                rect.left += size + ui::scale(hwnd, GAP);
            }
            label(
                hwnd,
                dc,
                &mut rect,
                DT_CENTER | DT_VCENTER | DT_END_ELLIPSIS,
            );
            if buffered {
                BitBlt(
                    paint_dc,
                    0,
                    0,
                    client_width,
                    client_height,
                    memory_dc,
                    0,
                    0,
                    SRCCOPY,
                );
                SelectObject(memory_dc, old_bitmap);
            }
            if !bitmap.is_null() {
                DeleteObject(bitmap);
            }
            if !memory_dc.is_null() {
                DeleteDC(memory_dc);
            }
            EndPaint(hwnd, &paint);
            0
        }
        WM_DESTROY => {
            KillTimer(hwnd, HIDE_TIMER);
            0
        }
        WM_NCDESTROY => {
            ui::detach(hwnd);
            DefWindowProcW(hwnd, msg, wp, lp)
        }
        _ => DefWindowProcW(hwnd, msg, wp, lp),
    }
}

unsafe fn set_opacity(hwnd: HWND) {
    SetLayeredWindowAttributes(
        hwnd,
        0,
        if ui::high_contrast() { 255 } else { 240 },
        LWA_ALPHA,
    );
}

pub struct Overlay {
    hwnd: HWND,
}
impl Overlay {
    #[allow(clippy::not_unsafe_ptr_arg_deref)]
    pub fn create(parent: HWND) -> Result<Self, String> {
        unsafe {
            let instance = GetModuleHandleW(null());
            let class = w("DictationHotkeyOverlay");
            let mut wc: WNDCLASSW = zeroed();
            wc.hInstance = instance;
            wc.lpszClassName = class.as_ptr();
            wc.lpfnWndProc = Some(proc);
            RegisterClassW(&wc);
            let hwnd = CreateWindowExW(
                WS_EX_NOACTIVATE
                    | WS_EX_TOOLWINDOW
                    | WS_EX_TOPMOST
                    | WS_EX_LAYERED
                    | WS_EX_TRANSPARENT,
                class.as_ptr(),
                w("").as_ptr(),
                WS_POPUP,
                0,
                0,
                0,
                0,
                parent,
                null_mut(),
                instance,
                null(),
            );
            if hwnd.is_null() {
                return Err("create status overlay failed".into());
            }
            ui::attach(hwnd, false);
            set_opacity(hwnd);
            Ok(Self { hwnd })
        }
    }
    pub fn recording(&self) {
        self.show(Mode::Recording, "Recording", None);
    }
    pub fn processing(&self) {
        self.show(Mode::Processing, "Processing…", None);
    }
    pub fn notice(&self, message: &str, important: bool) {
        // Click-through notices must expire even when they report a failure.
        self.show(
            Mode::Notice,
            message,
            Some(if important { 8000 } else { 3000 }),
        );
    }
    fn show(&self, mode: Mode, message: &str, timeout: Option<u32>) {
        unsafe {
            KillTimer(self.hwnd, HIDE_TIMER);
            let previous = MODE.replace(mode);
            // Keep the starting display through fallback and processing, even if focus moves.
            let anchor = if previous != Mode::Notice && IsWindowVisible(self.hwnd) != 0 {
                self.hwnd
            } else {
                GetForegroundWindow()
            };
            SetWindowTextW(self.hwnd, w(message).as_ptr());
            position(self.hwnd, anchor);
            InvalidateRect(self.hwnd, null(), 0);
            ShowWindow(self.hwnd, SW_SHOWNOACTIVATE);
            if let Some(ms) = timeout {
                SetTimer(self.hwnd, HIDE_TIMER, ms, None);
            }
        }
    }
    pub fn hide(&self) {
        unsafe {
            ShowWindow(self.hwnd, SW_HIDE);
            KillTimer(self.hwnd, HIDE_TIMER);
        }
    }
}
impl Drop for Overlay {
    fn drop(&mut self) {
        unsafe {
            if IsWindow(self.hwnd) != 0 {
                DestroyWindow(self.hwnd);
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn centers_on_the_taskbar_not_the_work_area() {
        let screen = RECT {
            left: -1920,
            top: -1080,
            right: 0,
            bottom: 0,
        };
        let mut info = MONITORINFO {
            rcMonitor: screen,
            rcWork: screen,
            ..Default::default()
        };
        info.rcWork.bottom -= 48;
        assert_eq!(origin(&info, 128, HEIGHT), (-1024, -40));
        // A 150% display and a different label width still center on the same display.
        info.rcWork.bottom = -72;
        assert_eq!(origin(&info, 180, 48), (-1050, -60));
    }

    #[test]
    fn stays_on_screen_with_no_bottom_taskbar_or_a_thin_one() {
        let screen = RECT {
            left: 0,
            top: 0,
            right: 1920,
            bottom: 1080,
        };
        let mut info = MONITORINFO {
            rcMonitor: screen,
            rcWork: screen,
            ..Default::default()
        };
        assert_eq!(origin(&info, 128, HEIGHT), (896, 1044));
        info.rcWork.bottom -= 30;
        assert_eq!(origin(&info, 128, HEIGHT), (896, 1048));
    }
}
