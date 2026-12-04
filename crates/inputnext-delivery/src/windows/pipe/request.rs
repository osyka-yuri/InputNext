#![allow(
    unsafe_code,
    reason = "This module owns stable overlapped request state and its cancellation lifecycle."
)]

use std::io;
use std::os::windows::io::{AsRawHandle, FromRawHandle, OwnedHandle};
use std::ptr::NonNull;

use windows_sys::Win32::Foundation::{
    ERROR_IO_INCOMPLETE, ERROR_IO_PENDING, ERROR_OPERATION_ABORTED, HANDLE,
};
use windows_sys::Win32::Storage::FileSystem::{ReadFile, WriteFile};
use windows_sys::Win32::System::IO::{CancelIoEx, GetOverlappedResult, OVERLAPPED};
use windows_sys::Win32::System::Threading::{CreateEventW, ResetEvent};

// Kernel-held pointers must survive moves of their Rust owner. Keep the allocation
// under raw ownership until the pipe has drained its requests.
pub(super) struct IoStorage<T>(NonNull<T>);

impl<T> IoStorage<T> {
    pub(super) fn new(value: T) -> Self {
        Self(Box::into_non_null(Box::new(value)))
    }

    pub(super) const fn as_ptr(&self) -> *mut T {
        self.0.as_ptr()
    }
}

impl<T> Drop for IoStorage<T> {
    fn drop(&mut self) {
        // SAFETY: new transferred the unique allocation to this owner. The pipe drains I/O
        // before dropping storage, and no other code reconstructs the box.
        drop(unsafe { Box::from_non_null(self.0) });
    }
}

#[derive(Debug)]
pub(super) enum Submission {
    Complete(u32),
    Pending,
}

#[derive(Debug)]
pub(super) enum Completion {
    Complete(u32),
    Pending,
    Aborted(io::Error),
}

pub(super) struct OverlappedRequest {
    event: OwnedHandle,
    overlapped: IoStorage<OVERLAPPED>,
    pending_pipe: Option<HANDLE>,
}

impl OverlappedRequest {
    pub(super) fn new() -> io::Result<Self> {
        Ok(Self {
            event: create_event()?,
            overlapped: IoStorage::new(OVERLAPPED::default()),
            pending_pipe: None,
        })
    }

    pub(super) fn is_pending(&self) -> bool {
        self.pending_pipe.is_some()
    }

    pub(super) fn event(&self) -> HANDLE {
        self.event.as_raw_handle().cast()
    }

    /// Starts an overlapped read using this request's stable completion state.
    ///
    /// # Safety
    /// `buffer` must point to writable storage for `length` bytes. If this returns `Pending`, the
    /// storage must stay allocated and inaccessible to Rust until `poll` reports a terminal
    /// result or `drain_blocking` returns. The pipe handle must remain open until then, and this
    /// request must be drained before it is dropped.
    pub(super) unsafe fn read(
        &mut self,
        pipe: HANDLE,
        buffer: *mut u8,
        length: u32,
    ) -> io::Result<Submission> {
        self.prepare()?;
        // SAFETY: the caller guarantees the buffer's validity through terminal completion.
        let result = unsafe {
            ReadFile(
                pipe,
                buffer,
                length,
                std::ptr::null_mut(),
                self.overlapped.as_ptr(),
            )
        };
        self.submission(pipe, result)
    }

    /// Starts an overlapped write using this request's stable completion state.
    ///
    /// # Safety
    /// `buffer` must point to initialized storage for `length` bytes. If this returns `Pending`,
    /// the storage must stay allocated and inaccessible to Rust until `poll` reports a terminal
    /// result or `drain_blocking` returns. The pipe handle must remain open until then, and this
    /// request must be drained before it is dropped.
    pub(super) unsafe fn write(
        &mut self,
        pipe: HANDLE,
        buffer: *const u8,
        length: u32,
    ) -> io::Result<Submission> {
        self.prepare()?;
        // SAFETY: the caller guarantees the buffer's validity through terminal completion.
        let result = unsafe {
            WriteFile(
                pipe,
                buffer,
                length,
                std::ptr::null_mut(),
                self.overlapped.as_ptr(),
            )
        };
        self.submission(pipe, result)
    }

    pub(super) fn poll(&mut self) -> io::Result<Completion> {
        let Some(pipe) = self.pending_pipe else {
            return Err(io::Error::other("pipe request is not pending"));
        };
        let mut bytes = 0_u32;
        // SAFETY: the request remains pending and its OVERLAPPED storage is stable.
        let result =
            unsafe { GetOverlappedResult(pipe, self.overlapped.as_ptr(), &raw mut bytes, 0) };
        if result != 0 {
            self.pending_pipe = None;
            return Ok(Completion::Complete(bytes));
        }

        let error = crate::windows::native::last_error();
        match error.raw_os_error() {
            Some(code) if code == ERROR_IO_INCOMPLETE.cast_signed() => Ok(Completion::Pending),
            Some(code) if code == ERROR_OPERATION_ABORTED.cast_signed() => {
                self.pending_pipe = None;
                Ok(Completion::Aborted(error))
            }
            _ => {
                self.pending_pipe = None;
                Err(error)
            }
        }
    }

    pub(super) fn cancel(&self) {
        if let Some(pipe) = self.pending_pipe {
            // SAFETY: the pipe and stable OVERLAPPED identify this live request.
            let _ = unsafe { CancelIoEx(pipe, self.overlapped.as_ptr()) };
        }
    }

    pub(super) fn drain_blocking(&mut self) {
        if let Some(pipe) = self.pending_pipe {
            let mut bytes = 0_u32;
            // SAFETY: blocking completion keeps the request storage live until it is terminal.
            unsafe { GetOverlappedResult(pipe, self.overlapped.as_ptr(), &raw mut bytes, 1) };
            self.pending_pipe = None;
        }
    }

    fn prepare(&mut self) -> io::Result<()> {
        if self.is_pending() {
            return Err(io::Error::other("pipe request is already pending"));
        }
        // SAFETY: the previous request is terminal and this event belongs to this request.
        if unsafe { ResetEvent(self.event()) } == 0 {
            return Err(crate::windows::native::last_error());
        }
        // SAFETY: the request is idle, so Windows has finished accessing this storage.
        unsafe {
            *self.overlapped.as_ptr() = OVERLAPPED {
                hEvent: self.event(),
                ..OVERLAPPED::default()
            };
        }
        Ok(())
    }

    fn submission(&mut self, pipe: HANDLE, result: i32) -> io::Result<Submission> {
        if result != 0 {
            self.pending_pipe = Some(pipe);
            return match self.poll()? {
                Completion::Complete(bytes) => Ok(Submission::Complete(bytes)),
                Completion::Pending => {
                    Err(io::Error::other("completed pipe request remained pending"))
                }
                Completion::Aborted(error) => Err(error),
            };
        }
        let error = crate::windows::native::last_error();
        if error.raw_os_error() == Some(ERROR_IO_PENDING.cast_signed()) {
            self.pending_pipe = Some(pipe);
            Ok(Submission::Pending)
        } else {
            Err(error)
        }
    }
}

fn create_event() -> io::Result<OwnedHandle> {
    // SAFETY: create an unnamed, manual-reset, initially nonsignaled event.
    let handle = unsafe { CreateEventW(std::ptr::null(), 1, 0, std::ptr::null()) };
    if handle.is_null() {
        return Err(crate::windows::native::last_error());
    }
    // SAFETY: CreateEventW returned one newly owned handle.
    Ok(unsafe { OwnedHandle::from_raw_handle(handle.cast()) })
}
