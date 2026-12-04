use std::io;
use std::os::windows::io::{AsHandle, AsRawHandle, FromRawHandle, OwnedHandle};
use std::sync::atomic::{AtomicU64, Ordering};

use inputnext_delivery::wire::{
    HEADER_SIZE, MAX_FRAME_SIZE, Message, decode_frame, decode_handshake, encode_frame,
    encode_handshake,
};
use inputnext_delivery::{Handshake, HandshakeKind, HeldUpdate, Observation, SessionConfiguration};
use windows_sys::Win32::Foundation::{
    GENERIC_READ, GENERIC_WRITE, INVALID_HANDLE_VALUE, WAIT_OBJECT_0, WAIT_TIMEOUT,
};
use windows_sys::Win32::Storage::FileSystem::{
    CreateFileW, FILE_ATTRIBUTE_NORMAL, FILE_FLAG_OVERLAPPED, OPEN_EXISTING, PIPE_ACCESS_DUPLEX,
    WriteFile,
};
use windows_sys::Win32::System::Pipes::{
    CreateNamedPipeW, PIPE_READMODE_BYTE, PIPE_TYPE_BYTE, PIPE_WAIT,
};
use windows_sys::Win32::System::Threading::{CreateEventW, WaitForSingleObject};

use super::{OverlappedPipe, WaitMode};

static NEXT_PIPE_ID: AtomicU64 = AtomicU64::new(1);

#[test]
fn an_additional_event_can_wake_a_handle_only_wait() -> io::Result<()> {
    let (server, _client) = connected_test_pipe()?;
    let mut pipe = OverlappedPipe::from_owned(server)?;
    // SAFETY: create a private, already signaled auto-reset event.
    let event = unsafe { CreateEventW(std::ptr::null(), 0, 1, std::ptr::null()) };
    if event.is_null() {
        return Err(io::Error::last_os_error());
    }
    // SAFETY: CreateEventW returned one newly owned handle.
    let event = unsafe { OwnedHandle::from_raw_handle(event) };
    pipe.wait_and_service_inner(None, &[event.as_handle()], WaitMode::HandlesOnly, 0)?;
    // SAFETY: the event is still owned here. Its signal was consumed by the pipe wait.
    assert_eq!(
        unsafe { WaitForSingleObject(event.as_raw_handle(), 0) },
        WAIT_TIMEOUT
    );
    Ok(())
}

#[test]
fn dropping_a_pipe_cancels_and_drains_a_pending_read() -> io::Result<()> {
    let (server, client) = connected_test_pipe()?;
    let mut pipe = OverlappedPipe::from_owned(server)?;
    pipe.start_read()?;
    assert!(pipe.read_request.is_pending());

    drop(pipe);
    drop(client);
    Ok(())
}

#[test]
fn prebuffered_header_and_payload_complete_without_a_wait() -> io::Result<()> {
    let (server, client) = connected_test_pipe()?;
    let handshake = Handshake {
        kind: HandshakeKind::Hello,
        nonce: [7; 16],
        configuration: empty_configuration(),
    };
    write_client_handshake(&client, &handshake)?;

    let mut pipe = OverlappedPipe::from_owned(server)?;
    pipe.start_read()?;
    assert!(!pipe.read_request.is_pending());
    assert_eq!(pipe.take_frame().map(decode_handshake), Some(Ok(handshake)));
    Ok(())
}

#[test]
fn queued_ready_handshake_uses_the_handshake_codec() -> io::Result<()> {
    let (server, client) = connected_test_pipe()?;
    let mut pipe = OverlappedPipe::from_owned(server)?;
    let handshake = Handshake {
        kind: HandshakeKind::Ready,
        nonce: [9; 16],
        configuration: empty_configuration(),
    };
    pipe.queue_handshake(&handshake)?;
    pipe.flush_until(super::super::uptime_ms().saturating_add(2_000), None)?;

    let mut encoded = [0; MAX_FRAME_SIZE];
    let size = encode_handshake(&handshake, &mut encoded)
        .map_err(|_| io::Error::other("test handshake must be encodable"))?;
    let mut received = vec![0; size];
    read_client_exact(&client, &mut received)?;
    assert_eq!(decode_handshake(&received), Ok(handshake));
    Ok(())
}

#[test]
fn closing_waits_for_both_operations_with_the_peer_still_connected() -> io::Result<()> {
    let (server, _client) = connected_test_pipe()?;
    let mut pipe = OverlappedPipe::from_owned(server)?;
    pipe.start_read()?;
    assert!(pipe.read_request.is_pending());

    leave_write_pending(&mut pipe)?;
    pipe.cancel_and_drain();
    assert!(!pipe.read_request.is_pending());
    assert!(pipe.is_write_idle());
    for event in [pipe.read_request.event(), pipe.write_request.event()] {
        // SAFETY: both manual-reset operation events remain owned by the pipe.
        assert_eq!(unsafe { WaitForSingleObject(event, 0) }, WAIT_OBJECT_0);
    }
    pipe.cancel_and_drain();
    Ok(())
}

#[test]
fn complete_close_is_delivered_before_the_next_read_observes_eof() -> io::Result<()> {
    let (server, client) = connected_test_pipe()?;
    let mut pipe = OverlappedPipe::from_owned(server)?;
    pipe.start_read()?;
    assert!(pipe.read_request.is_pending());
    let mut pipe = Box::new(pipe);

    write_client_frame(&client, &Message::Close)?;
    pipe.wait_and_service_with_parent(None, 2_000)?;
    assert_eq!(pipe.complete_frame, Some(HEADER_SIZE));
    drop(client);

    assert_eq!(
        pipe.take_frame().map(decode_frame),
        Some(Ok(Message::Close))
    );
    assert!(pipe.start_read().is_err());
    Ok(())
}

#[test]
fn only_close_is_accepted_when_a_buffered_frame_survives_write_failure() -> io::Result<()> {
    for message in [Message::Pong { challenge: 1 }, Message::Close] {
        let (server, client) = connected_test_pipe()?;
        let mut pipe = OverlappedPipe::from_owned(server)?;
        leave_write_pending(&mut pipe)?;
        // The pending write may already have completed in the kernel. Queue one more so
        // servicing the completed write must still observe the closed peer.
        pipe.queue_message(&Message::Ping { challenge: 1 })?;
        write_client_frame(&client, &message)?;
        pipe.start_read()?;
        assert!(pipe.complete_frame.is_some());
        drop(client);
        // SAFETY: the write operation retains its event while this pipe is live.
        assert_eq!(
            unsafe { WaitForSingleObject(pipe.write_request.event(), 2_000) },
            WAIT_OBJECT_0
        );
        pipe.wait_and_service(std::ptr::null_mut(), &[], 0)?;
        assert!(pipe.has_failure());
        let result = super::super::finish_failed_transport(&mut pipe);
        if message == Message::Close {
            assert!(result.is_ok());
        } else {
            assert!(matches!(result, Err(super::super::RunError::Io(error))
                if error.kind() == io::ErrorKind::BrokenPipe));
        }
    }
    Ok(())
}

fn leave_write_pending(pipe: &mut OverlappedPipe) -> io::Result<()> {
    // Fill the outbound buffer while the peer leaves its read side idle.
    for sequence in 1..=1024 {
        pipe.queue_message(&observation(sequence))?;
        if pipe.write_request.is_pending() {
            return Ok(());
        }
    }
    Err(io::Error::other("test write did not become pending"))
}

fn empty_configuration() -> SessionConfiguration {
    SessionConfiguration::new(&[], &[], false, false, false)
        .unwrap_or_else(|error| panic!("empty test catalogue must be valid: {error:?}"))
}

fn observation(sequence: u64) -> Message {
    Message::Observation(Observation {
        generation: 1,
        sequence,
        connection_id: 1,
        captured_qpc: 1,
        held: HeldUpdate::Replace(0),
        wheel_edges: 0,
        gesture: None,
    })
}

fn write_client_handshake(client: &OwnedHandle, handshake: &Handshake) -> io::Result<()> {
    let mut encoded = [0; MAX_FRAME_SIZE];
    let size = encode_handshake(handshake, &mut encoded)
        .map_err(|_| io::Error::other("test handshake must be encodable"))?;
    write_client_bytes(client, &encoded[..size])
}

fn write_client_frame(client: &OwnedHandle, message: &Message) -> io::Result<()> {
    let mut encoded = [0; MAX_FRAME_SIZE];
    let Ok(size) = encode_frame(message, &mut encoded) else {
        panic!("fixture frame must encode");
    };
    write_client_bytes(client, &encoded[..size])
}

fn write_client_bytes(client: &OwnedHandle, bytes: &[u8]) -> io::Result<()> {
    let size = u32::try_from(bytes.len()).map_err(io::Error::other)?;
    let mut written = 0;
    // SAFETY: the client handle is synchronous and the encoded data and count outlive the call.
    if unsafe {
        WriteFile(
            client.as_raw_handle().cast(),
            bytes.as_ptr(),
            size,
            &raw mut written,
            std::ptr::null_mut(),
        )
    } == 0
    {
        return Err(io::Error::last_os_error());
    }
    assert_eq!(written, size);
    Ok(())
}

fn read_client_exact(client: &OwnedHandle, bytes: &mut [u8]) -> io::Result<()> {
    use windows_sys::Win32::Storage::FileSystem::ReadFile;

    let mut read = 0;
    let size = u32::try_from(bytes.len()).map_err(io::Error::other)?;
    // SAFETY: the synchronous client handle is open and the output slice bounds the read.
    if unsafe {
        ReadFile(
            client.as_raw_handle().cast(),
            bytes.as_mut_ptr(),
            size,
            &raw mut read,
            std::ptr::null_mut(),
        )
    } == 0
    {
        return Err(io::Error::last_os_error());
    }
    if read != size {
        return Err(io::Error::new(
            io::ErrorKind::UnexpectedEof,
            "pipe handshake was truncated",
        ));
    }
    Ok(())
}

fn connected_test_pipe() -> io::Result<(OwnedHandle, OwnedHandle)> {
    let pipe_id = NEXT_PIPE_ID.fetch_add(1, Ordering::Relaxed);
    let pipe_name = format!(
        r"\\.\pipe\inputnext-delivery-test-{}-{pipe_id}",
        std::process::id()
    );
    let pipe_name: Vec<u16> = pipe_name.encode_utf16().chain([0]).collect();
    // SAFETY: the name is nul-terminated and all scalar pipe parameters are valid.
    let server = unsafe {
        CreateNamedPipeW(
            pipe_name.as_ptr(),
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
            1,
            4096,
            4096,
            0,
            std::ptr::null(),
        )
    };
    if server == INVALID_HANDLE_VALUE {
        return Err(io::Error::last_os_error());
    }
    // SAFETY: CreateNamedPipeW returned one newly owned server handle.
    let server = unsafe { OwnedHandle::from_raw_handle(server.cast()) };

    // SAFETY: the same local pipe name is valid and access rights match the duplex endpoint.
    let client = unsafe {
        CreateFileW(
            pipe_name.as_ptr(),
            GENERIC_READ | GENERIC_WRITE,
            0,
            std::ptr::null(),
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,
            std::ptr::null_mut(),
        )
    };
    if client == INVALID_HANDLE_VALUE {
        return Err(io::Error::last_os_error());
    }
    // SAFETY: CreateFileW returned one newly owned client handle.
    let client = unsafe { OwnedHandle::from_raw_handle(client.cast()) };
    Ok((server, client))
}
