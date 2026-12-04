#![allow(
    unsafe_code,
    reason = "This module owns pipe buffers and coordinates their native I/O lifecycle."
)]

mod request;

use std::collections::VecDeque;
use std::io;
use std::os::windows::io::{AsRawHandle, BorrowedHandle, OwnedHandle};

use inputnext_delivery::Handshake;
use inputnext_delivery::wire::{
    HEADER_SIZE, MAX_FRAME_SIZE, Message, encode_frame, encode_handshake, payload_len_from_header,
};
use windows_sys::Win32::Foundation::{HANDLE, WAIT_FAILED, WAIT_OBJECT_0, WAIT_TIMEOUT};
use windows_sys::Win32::System::Threading::WaitForMultipleObjects;

use super::native::{uptime_ms, wait_for_messages_and_handles};
use request::{Completion, IoStorage, OverlappedRequest, Submission};

const OUTBOUND_CAPACITY: usize = 32;
const WAIT_HANDLE_CAPACITY: usize = 8;
const INFINITE: u32 = u32::MAX;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
enum PipeState {
    Open,
    Draining,
    Failed,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
enum WaitMode {
    HandlesOnly,
    MessagesAndHandles,
}

pub(super) struct OverlappedPipe {
    pipe: OwnedHandle,
    read_request: OverlappedRequest,
    write_request: OverlappedRequest,
    read_buffer: IoStorage<[u8; MAX_FRAME_SIZE]>,
    read_used: usize,
    read_target: usize,
    complete_frame: Option<usize>,
    write_buffer: IoStorage<[u8; MAX_FRAME_SIZE]>,
    write_len: usize,
    write_offset: usize,
    write_queue: VecDeque<Message>,
    state: PipeState,
}

impl OverlappedPipe {
    pub(super) fn from_owned(pipe: OwnedHandle) -> io::Result<Self> {
        Ok(Self {
            pipe,
            read_request: OverlappedRequest::new()?,
            write_request: OverlappedRequest::new()?,
            read_buffer: IoStorage::new([0; MAX_FRAME_SIZE]),
            read_used: 0,
            read_target: HEADER_SIZE,
            complete_frame: None,
            write_buffer: IoStorage::new([0; MAX_FRAME_SIZE]),
            write_len: 0,
            write_offset: 0,
            write_queue: VecDeque::new(),
            state: PipeState::Open,
        })
    }

    pub(super) fn raw(&self) -> HANDLE {
        self.pipe.as_raw_handle().cast()
    }

    fn start_read(&mut self) -> io::Result<()> {
        if self.state != PipeState::Open
            || self.read_request.is_pending()
            || self.complete_frame.is_some()
        {
            return Ok(());
        }
        let result = self.issue_read();
        if result.is_err() {
            self.fail_and_cancel();
        }
        result
    }

    pub(super) fn queue_message(&mut self, message: &Message) -> io::Result<()> {
        if self.state != PipeState::Open {
            return Err(io::Error::new(io::ErrorKind::BrokenPipe, "pipe is closing"));
        }
        if self.write_queue.len() >= OUTBOUND_CAPACITY {
            return Err(io::Error::new(
                io::ErrorKind::WouldBlock,
                "outbound pipe queue is full",
            ));
        }
        self.write_queue.push_back(message.clone());
        let result = self.begin_write();
        if result.is_err() {
            self.fail_and_cancel();
        }
        result
    }

    pub(super) fn queue_handshake(&mut self, handshake: &Handshake) -> io::Result<()> {
        if self.state != PipeState::Open {
            return Err(io::Error::new(io::ErrorKind::BrokenPipe, "pipe is closing"));
        }
        if self.write_request.is_pending() || self.write_len != 0 || !self.write_queue.is_empty() {
            return Err(io::Error::new(
                io::ErrorKind::WouldBlock,
                "handshake cannot overtake queued pipe output",
            ));
        }
        // Startup handshakes contain the immutable binding catalogue and are deliberately
        // written outside the bounded runtime Message queue.
        // SAFETY: no write is pending and the queue is empty, so this buffer is idle.
        let buffer = unsafe { &mut *self.write_buffer.as_ptr() };
        self.write_len = encode_handshake(handshake, buffer).map_err(|_| {
            io::Error::new(io::ErrorKind::InvalidData, "outbound handshake is invalid")
        })?;
        self.write_offset = 0;
        let result = self.issue_write();
        if result.is_err() {
            self.fail_and_cancel();
        }
        result
    }

    pub(super) fn read_frame_until(
        &mut self,
        deadline: u64,
        parent: Option<HANDLE>,
    ) -> io::Result<Vec<u8>> {
        self.start_read()?;
        loop {
            if let Some(frame) = self.take_frame() {
                return Ok(frame.to_vec());
            }
            let remaining = deadline.saturating_sub(uptime_ms());
            if remaining == 0 {
                return Err(io::Error::new(
                    io::ErrorKind::TimedOut,
                    "pipe handshake deadline expired",
                ));
            }
            let timeout = u32::try_from(remaining).unwrap_or(INFINITE - 1);
            self.wait_and_service_with_parent(parent, timeout)?;
        }
    }

    pub(super) fn flush_until(&mut self, deadline: u64, parent: Option<HANDLE>) -> io::Result<()> {
        while !self.is_write_idle() {
            let remaining = deadline.saturating_sub(uptime_ms());
            if remaining == 0 {
                return Err(io::Error::new(
                    io::ErrorKind::TimedOut,
                    "pipe write deadline expired",
                ));
            }
            let timeout = u32::try_from(remaining).unwrap_or(INFINITE - 1);
            self.wait_and_service_with_parent(parent, timeout)?;
        }
        Ok(())
    }

    pub(super) fn wait_and_service(
        &mut self,
        parent: HANDLE,
        additional_handles: &[BorrowedHandle<'_>],
        timeout_ms: u32,
    ) -> io::Result<()> {
        self.start_read()?;
        if self.complete_frame.is_none() {
            self.wait_and_service_inner(
                Some(parent),
                additional_handles,
                WaitMode::MessagesAndHandles,
                timeout_ms,
            )?;
        }
        if self.complete_frame.is_some() && self.write_request.is_pending() {
            // Keep a completed frame so the supervisor can recognize a final Close.
            let _ = self.service_write();
        }
        Ok(())
    }

    pub(super) fn take_frame(&mut self) -> Option<&[u8]> {
        let frame_length = self.complete_frame.take()?;
        self.read_used = 0;
        self.read_target = HEADER_SIZE;
        // The next service pass re-arms the read after the caller handles this frame.
        // SAFETY: a complete frame has no pending read. The borrow prevents rearming it.
        let buffer = unsafe { &*self.read_buffer.as_ptr() };
        Some(&buffer[..frame_length])
    }

    pub(super) fn has_failure(&self) -> bool {
        self.state == PipeState::Failed
    }

    pub(super) fn cancel_and_drain(&mut self) {
        if self.state == PipeState::Open {
            self.state = PipeState::Draining;
            self.cancel_pending_io();
        }
        self.complete_frame = None;
        self.write_queue.clear();
        self.drain_pending_io_blocking();
        self.write_len = 0;
        self.write_offset = 0;
    }

    fn wait_and_service_with_parent(
        &mut self,
        parent: Option<HANDLE>,
        timeout_ms: u32,
    ) -> io::Result<()> {
        self.wait_and_service_inner(parent, &[], WaitMode::HandlesOnly, timeout_ms)
    }

    fn wait_and_service_inner(
        &mut self,
        parent: Option<HANDLE>,
        additional_handles: &[BorrowedHandle<'_>],
        mode: WaitMode,
        timeout_ms: u32,
    ) -> io::Result<()> {
        if self.state == PipeState::Open
            && let Err(error) = self.begin_write()
        {
            self.fail_and_cancel();
            return Err(error);
        }
        if self.complete_frame.is_some() && !self.write_request.is_pending() && self.write_len == 0
        {
            return Ok(());
        }

        let mut handles = [std::ptr::null_mut(); WAIT_HANDLE_CAPACITY];
        let mut count = 0_u32;
        let mut read_index = None;
        let mut write_index = None;
        let mut parent_index = None;
        if let Some(parent) = parent {
            parent_index = Some(count);
            handles[count as usize] = parent;
            count += 1;
        }
        if self.read_request.is_pending() {
            read_index = Some(count);
            handles[count as usize] = self.read_request.event();
            count += 1;
        }
        if self.write_request.is_pending() {
            write_index = Some(count);
            handles[count as usize] = self.write_request.event();
            count += 1;
        }
        if additional_handles.len() > handles.len() - count as usize {
            return Err(io::Error::new(
                io::ErrorKind::InvalidInput,
                "too many handles for a pipe wait",
            ));
        }
        for handle in additional_handles {
            handles[count as usize] = handle.as_raw_handle();
            count += 1;
        }

        let result = match mode {
            WaitMode::MessagesAndHandles => {
                wait_for_messages_and_handles(&handles[..count as usize], timeout_ms)
            }
            WaitMode::HandlesOnly if count == 0 => return Ok(()),
            WaitMode::HandlesOnly => {
                // SAFETY: every included handle is live for the duration of the bounded wait.
                unsafe { WaitForMultipleObjects(count, handles.as_ptr(), 0, timeout_ms) }
            }
        };
        if result == WAIT_TIMEOUT
            || mode == WaitMode::MessagesAndHandles && result == WAIT_OBJECT_0 + count
        {
            return Ok(());
        }
        if result == WAIT_FAILED {
            let error = crate::windows::native::last_error();
            self.fail_and_cancel();
            return Err(error);
        }
        let Some(index) = result
            .checked_sub(WAIT_OBJECT_0)
            .filter(|index| *index < count)
        else {
            let error = io::Error::other("pipe wait returned an unexpected status");
            self.fail_and_cancel();
            return Err(error);
        };
        if parent_index == Some(index) {
            let error = io::Error::new(io::ErrorKind::BrokenPipe, "parent process exited");
            self.fail_and_cancel();
            return Err(error);
        }

        if read_index == Some(index)
            && let Err(error) = self.service_read()
        {
            self.fail_and_cancel();
            return Err(error);
        }
        if write_index == Some(index)
            && let Err(error) = self.service_write()
        {
            self.fail_and_cancel();
            return Err(error);
        }
        Ok(())
    }

    fn issue_read(&mut self) -> io::Result<()> {
        loop {
            let remaining = self.read_target - self.read_used;
            let remaining = u32::try_from(remaining).map_err(|_| {
                io::Error::new(io::ErrorKind::InvalidData, "pipe read size is invalid")
            })?;
            // SAFETY: the preceding read is terminal. The slice bounds the next request.
            let buffer = unsafe { &mut *self.read_buffer.as_ptr() };
            let buffer = buffer[self.read_used..self.read_target].as_mut_ptr();
            // SAFETY: the connection retains the handle, request, and buffer until completion.
            match unsafe { self.read_request.read(self.raw(), buffer, remaining)? } {
                Submission::Complete(bytes_read) => {
                    self.accept_read(bytes_read as usize)?;
                    if self.complete_frame.is_some() || self.state != PipeState::Open {
                        return Ok(());
                    }
                }
                Submission::Pending => return Ok(()),
            }
        }
    }

    fn service_read(&mut self) -> io::Result<()> {
        let result = self.service_read_inner();
        if result.is_err() && self.state == PipeState::Open {
            self.fail_and_cancel();
        }
        result
    }

    fn service_read_inner(&mut self) -> io::Result<()> {
        match self.read_request.poll()? {
            Completion::Pending => Ok(()),
            Completion::Aborted(_) if self.state != PipeState::Open => Ok(()),
            Completion::Aborted(error) => Err(error),
            Completion::Complete(bytes) => {
                self.accept_read(bytes as usize)?;
                self.continue_read()
            }
        }
    }

    fn accept_read(&mut self, bytes: usize) -> io::Result<()> {
        if bytes == 0 {
            return Err(io::Error::new(
                io::ErrorKind::UnexpectedEof,
                "peer closed the pipe",
            ));
        }
        self.read_used = self.read_used.checked_add(bytes).ok_or_else(|| {
            io::Error::new(io::ErrorKind::InvalidData, "pipe read size overflowed")
        })?;
        if self.read_used > self.read_target || self.read_used > MAX_FRAME_SIZE {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                "pipe read exceeded frame bounds",
            ));
        }
        if self.read_used == HEADER_SIZE && self.read_target == HEADER_SIZE {
            // SAFETY: read completion returned the buffer to the connection.
            let buffer = unsafe { &*self.read_buffer.as_ptr() };
            let header: &[u8; HEADER_SIZE] = buffer[..HEADER_SIZE]
                .try_into()
                .map_err(|_| io::Error::new(io::ErrorKind::InvalidData, "short frame header"))?;
            let payload = payload_len_from_header(header)
                .map_err(|_| io::Error::new(io::ErrorKind::InvalidData, "invalid frame header"))?;
            self.read_target = HEADER_SIZE + payload;
        }
        if self.read_used == self.read_target {
            self.complete_frame = Some(self.read_target);
        }
        Ok(())
    }

    fn continue_read(&mut self) -> io::Result<()> {
        if self.complete_frame.is_none() && self.state == PipeState::Open {
            self.issue_read()?;
        }
        Ok(())
    }

    fn begin_write(&mut self) -> io::Result<()> {
        if self.write_request.is_pending() || self.write_len != 0 || self.state != PipeState::Open {
            return Ok(());
        }
        if !self.prepare_front_write()? {
            return Ok(());
        }
        self.issue_write()
    }

    fn issue_write(&mut self) -> io::Result<()> {
        loop {
            let remaining = self.write_len - self.write_offset;
            let remaining = u32::try_from(remaining).map_err(|_| {
                io::Error::new(io::ErrorKind::InvalidData, "pipe write size is invalid")
            })?;
            // SAFETY: the preceding write is terminal. The slice bounds the next request.
            let buffer = unsafe { &*self.write_buffer.as_ptr() };
            let buffer = buffer[self.write_offset..self.write_len].as_ptr();
            // SAFETY: the connection retains the handle, request, and buffer until completion.
            match unsafe { self.write_request.write(self.raw(), buffer, remaining)? } {
                Submission::Complete(bytes_written) => {
                    self.accept_write(bytes_written as usize)?;
                    if self.write_offset < self.write_len {
                        continue;
                    }
                    if !self.finish_current_write()? {
                        return Ok(());
                    }
                }
                Submission::Pending => return Ok(()),
            }
        }
    }

    fn service_write(&mut self) -> io::Result<()> {
        let result = self.service_write_inner();
        if result.is_err() && self.state == PipeState::Open {
            self.fail_and_cancel();
        }
        result
    }

    fn service_write_inner(&mut self) -> io::Result<()> {
        match self.write_request.poll()? {
            Completion::Pending => Ok(()),
            Completion::Aborted(_) if self.state != PipeState::Open => {
                self.write_len = 0;
                self.write_offset = 0;
                Ok(())
            }
            Completion::Aborted(error) => Err(error),
            Completion::Complete(bytes) => {
                self.accept_write(bytes as usize)?;
                self.continue_write()
            }
        }
    }

    fn accept_write(&mut self, bytes: usize) -> io::Result<()> {
        if bytes == 0 || self.write_offset.saturating_add(bytes) > self.write_len {
            return Err(io::Error::new(
                io::ErrorKind::WriteZero,
                "pipe write made no progress",
            ));
        }
        self.write_offset += bytes;
        Ok(())
    }

    fn continue_write(&mut self) -> io::Result<()> {
        if self.state != PipeState::Open {
            self.write_len = 0;
            self.write_offset = 0;
            self.write_queue.clear();
            return Ok(());
        }
        if self.write_offset < self.write_len {
            self.issue_write()?;
            return Ok(());
        }
        if !self.finish_current_write()? {
            return Ok(());
        }
        self.issue_write()
    }

    fn finish_current_write(&mut self) -> io::Result<bool> {
        let _ = self.write_queue.pop_front();
        self.prepare_front_write()
    }

    fn prepare_front_write(&mut self) -> io::Result<bool> {
        self.write_len = 0;
        self.write_offset = 0;
        if self.state != PipeState::Open {
            self.write_queue.clear();
            return Ok(false);
        }
        let Some(message) = self.write_queue.front() else {
            return Ok(false);
        };
        // SAFETY: the preceding write is terminal before we encode the next frame.
        let buffer = unsafe { &mut *self.write_buffer.as_ptr() };
        self.write_len = encode_frame(message, buffer).map_err(|_| {
            io::Error::new(io::ErrorKind::InvalidData, "outbound message is invalid")
        })?;
        Ok(true)
    }

    fn is_write_idle(&self) -> bool {
        !self.write_request.is_pending() && self.write_len == 0 && self.write_queue.is_empty()
    }

    fn fail_and_cancel(&mut self) {
        if self.state == PipeState::Open {
            self.state = PipeState::Failed;
            self.cancel_pending_io();
        } else if self.state == PipeState::Draining {
            self.state = PipeState::Failed;
        }
        self.write_queue.clear();
    }

    fn cancel_pending_io(&mut self) {
        self.read_request.cancel();
        self.write_request.cancel();
    }

    fn drain_pending_io_blocking(&mut self) {
        self.read_request.drain_blocking();
        self.write_request.drain_blocking();
    }
}

impl Drop for OverlappedPipe {
    fn drop(&mut self) {
        self.cancel_and_drain();
    }
}

#[cfg(test)]
mod tests;
