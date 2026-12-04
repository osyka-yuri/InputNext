#![allow(
    unsafe_code,
    reason = "Windows process and named-pipe queries require FFI."
)]

mod token;

use std::ffi::{OsStr, OsString};
use std::fs::OpenOptions;
use std::io;
use std::os::windows::fs::OpenOptionsExt;
use std::os::windows::io::{AsHandle, AsRawHandle, FromRawHandle, OwnedHandle};

use super::native::{
    active_input_desktop_name, current_desktop_name, last_error, process_creation_time, uptime_ms,
};
use super::pipe::OverlappedPipe;
use windows_sys::Win32::Foundation::{
    ERROR_PIPE_BUSY, ERROR_SEM_TIMEOUT, HANDLE, INVALID_HANDLE_VALUE, WAIT_OBJECT_0, WAIT_TIMEOUT,
};
use windows_sys::Win32::Storage::FileSystem::{FILE_FLAG_OVERLAPPED, SECURITY_IDENTIFICATION};
use windows_sys::Win32::System::Pipes::{
    GetNamedPipeInfo, GetNamedPipeServerProcessId, PIPE_TYPE_MESSAGE, WaitNamedPipeW,
};
use windows_sys::Win32::System::Threading::{
    OpenProcess, PROCESS_QUERY_LIMITED_INFORMATION, PROCESS_SYNCHRONIZE, WaitForSingleObject,
};

const PARENT_ACCESS: u32 = PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_SYNCHRONIZE;
const PIPE_PREFIX: &str = r"\\.\pipe\InputNext.Delivery.";

#[derive(Debug)]
pub(super) enum BootstrapError {
    Arguments(&'static str),
    Io(io::Error),
    Peer(&'static str),
    Busy,
    Abandoned,
}

impl std::fmt::Display for BootstrapError {
    fn fmt(&self, formatter: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::Arguments(error) => write!(formatter, "invalid arguments: {error}"),
            Self::Io(error) => write!(formatter, "Windows operation failed: {error}"),
            Self::Peer(error) => write!(formatter, "peer validation failed: {error}"),
            Self::Busy => formatter.write_str("another system input delivery session is active"),
            Self::Abandoned => formatter.write_str("system input delivery mutex was abandoned"),
        }
    }
}

impl From<io::Error> for BootstrapError {
    fn from(error: io::Error) -> Self {
        Self::Io(error)
    }
}

#[derive(Debug)]
pub(super) struct Arguments {
    pipe_name: String,
    pub(super) nonce: [u8; 16],
    parent_pid: u32,
    parent_creation_time: u64,
}

impl Arguments {
    pub(super) fn parse(arguments: &[OsString]) -> Result<Self, BootstrapError> {
        let [pipe_name, nonce_text, parent_pid, parent_creation_time] = arguments else {
            return Err(BootstrapError::Arguments(
                "expected exactly four positional arguments",
            ));
        };
        let pipe_name = pipe_name
            .to_str()
            .ok_or(BootstrapError::Arguments("pipe name is not UTF-8"))?;
        if !pipe_name
            .strip_prefix(PIPE_PREFIX)
            .is_some_and(is_lower_hex_id)
        {
            return Err(BootstrapError::Arguments(
                "pipe name is not a private local endpoint",
            ));
        }
        let nonce_text = nonce_text
            .to_str()
            .ok_or(BootstrapError::Arguments("nonce is not ASCII"))?;
        if !is_lower_hex_id(nonce_text) {
            return Err(BootstrapError::Arguments(
                "nonce must be 32 lowercase hex digits",
            ));
        }
        let mut nonce = [0_u8; 16];
        for (index, byte) in nonce.iter_mut().enumerate() {
            let high = hex_nibble(nonce_text.as_bytes()[index * 2]);
            let low = hex_nibble(nonce_text.as_bytes()[index * 2 + 1]);
            *byte = (high << 4) | low;
        }
        let parent_pid = parse_decimal::<u32>(parent_pid, "parent PID")?;
        if parent_pid == 0 || parent_pid == u32::MAX {
            return Err(BootstrapError::Arguments(
                "parent PID is outside the supported range",
            ));
        }
        let parent_creation_time =
            parse_decimal::<u64>(parent_creation_time, "parent creation time")?;
        if parent_creation_time == 0 {
            return Err(BootstrapError::Arguments(
                "parent creation time must be nonzero",
            ));
        }
        Ok(Self {
            pipe_name: pipe_name.to_owned(),
            nonce,
            parent_pid,
            parent_creation_time,
        })
    }
}

fn is_lower_hex_id(value: &str) -> bool {
    value.len() == 32
        && value
            .bytes()
            .all(|byte| byte.is_ascii_digit() || (b'a'..=b'f').contains(&byte))
}

fn parse_decimal<T>(argument: &OsStr, label: &'static str) -> Result<T, BootstrapError>
where
    T: std::str::FromStr,
{
    let text = argument
        .to_str()
        .ok_or(BootstrapError::Arguments("numeric argument is not ASCII"))?;
    if text.is_empty() || !text.bytes().all(|byte| byte.is_ascii_digit()) {
        return Err(BootstrapError::Arguments(label));
    }
    text.parse().map_err(|_| BootstrapError::Arguments(label))
}

const fn hex_nibble(value: u8) -> u8 {
    if value >= b'a' {
        value - b'a' + 10
    } else {
        value - b'0'
    }
}

#[derive(Debug)]
pub(super) struct ParentProcess {
    handle: OwnedHandle,
    process_id: u32,
    session_id: u32,
    logon_sid: Vec<u8>,
    desktop_name: Vec<u16>,
}

impl ParentProcess {
    pub(super) const fn process_id(&self) -> u32 {
        self.process_id
    }

    pub(super) fn raw(&self) -> HANDLE {
        self.handle.as_raw_handle()
    }

    pub(super) fn duplicate_handle(&self) -> io::Result<OwnedHandle> {
        self.handle.as_handle().try_clone_to_owned()
    }

    pub(super) fn desktop_name(&self) -> &[u16] {
        &self.desktop_name
    }

    pub(super) fn is_alive(&self) -> io::Result<bool> {
        process_is_alive(self.raw())
    }
}

fn process_is_alive(process: HANDLE) -> io::Result<bool> {
    // SAFETY: the retained process handle has PROCESS_SYNCHRONIZE access.
    match unsafe { WaitForSingleObject(process, 0) } {
        WAIT_TIMEOUT => Ok(true),
        WAIT_OBJECT_0 => Ok(false),
        _ => Err(last_error()),
    }
}

pub(super) fn connect_and_verify(
    arguments: &Arguments,
    deadline: u64,
) -> Result<(OverlappedPipe, ParentProcess), BootstrapError> {
    let parent_handle = open_expected_parent(arguments)?;
    let mut path: Vec<u16> = arguments.pipe_name.encode_utf16().collect();
    path.push(0);
    while uptime_ms() < deadline {
        if !process_is_alive(parent_handle.as_raw_handle())? {
            return Err(BootstrapError::Peer(
                "parent process exited before connection",
            ));
        }
        let remaining = deadline.saturating_sub(uptime_ms()).min(100);
        if remaining == 0 {
            break;
        }
        // SAFETY: a valid nul-terminated local pipe name is passed to a bounded wait.
        let waited = unsafe { WaitNamedPipeW(path.as_ptr(), remaining as u32) };
        if waited == 0 {
            let error = last_error();
            if error.raw_os_error() == Some(ERROR_SEM_TIMEOUT.cast_signed()) {
                continue;
            }
            return Err(BootstrapError::Io(error));
        }
        let file = match OpenOptions::new()
            .read(true)
            .write(true)
            .share_mode(0)
            .custom_flags(FILE_FLAG_OVERLAPPED)
            // Allow identity queries without granting impersonation rights to the server.
            .security_qos_flags(SECURITY_IDENTIFICATION)
            .open(&arguments.pipe_name)
        {
            Ok(file) => file,
            Err(error) if error.raw_os_error() == Some(ERROR_PIPE_BUSY.cast_signed()) => continue,
            Err(error) => return Err(BootstrapError::Io(error)),
        };
        let handle: OwnedHandle = file.into();
        // The retained process handle prevents PID reuse after the creation-time check.
        verify_server_process(handle.as_raw_handle(), arguments.parent_pid)?;
        verify_pipe_kind(handle.as_raw_handle())?;
        if !process_is_alive(parent_handle.as_raw_handle())? {
            return Err(BootstrapError::Peer("pipe server process exited"));
        }
        let parent = validate_parent_context(parent_handle, arguments.parent_pid)?;
        let pipe = OverlappedPipe::from_owned(handle)?;
        return Ok((pipe, parent));
    }
    Err(BootstrapError::Io(io::Error::new(
        io::ErrorKind::TimedOut,
        "pipe connection exceeded initialization deadline",
    )))
}

fn open_expected_parent(arguments: &Arguments) -> Result<OwnedHandle, BootstrapError> {
    // SAFETY: OpenProcess requests only query and wait rights for the expected process ID.
    let handle = unsafe { OpenProcess(PARENT_ACCESS, 0, arguments.parent_pid) };
    if handle.is_null() || handle == INVALID_HANDLE_VALUE {
        return Err(BootstrapError::Io(last_error()));
    }
    // SAFETY: OpenProcess returned one new owned process handle.
    let handle = unsafe { OwnedHandle::from_raw_handle(handle) };
    let actual_creation = process_creation_time(handle.as_raw_handle())?;
    if actual_creation != arguments.parent_creation_time {
        return Err(BootstrapError::Peer(
            "parent process creation time does not match",
        ));
    }
    Ok(handle)
}

fn validate_parent_context(
    handle: OwnedHandle,
    process_id: u32,
) -> Result<ParentProcess, BootstrapError> {
    let identity = token::verify_peer_tokens(handle.as_raw_handle())?;
    let desktop_name = current_desktop_name()?.encode_utf16().collect::<Vec<_>>();
    let input_desktop = active_input_desktop_name()?;
    if !desktop_name
        .iter()
        .copied()
        .eq(input_desktop.encode_utf16())
    {
        return Err(BootstrapError::Peer(
            "process is not on the active input desktop",
        ));
    }
    Ok(ParentProcess {
        handle,
        process_id,
        session_id: identity.session_id,
        logon_sid: identity.logon_sid,
        desktop_name,
    })
}

fn verify_server_process(pipe: HANDLE, expected: u32) -> Result<(), BootstrapError> {
    let mut actual = 0_u32;
    // SAFETY: the connected pipe handle and output PID pointer are valid.
    if unsafe { GetNamedPipeServerProcessId(pipe, &raw mut actual) } == 0 {
        return Err(BootstrapError::Io(last_error()));
    }
    if actual != expected {
        return Err(BootstrapError::Peer(
            "pipe server PID does not match parent",
        ));
    }
    Ok(())
}

fn verify_pipe_kind(pipe: HANDLE) -> Result<(), BootstrapError> {
    let mut flags = 0_u32;
    // SAFETY: all pointers are valid output locals and the handle is a named pipe.
    if unsafe {
        GetNamedPipeInfo(
            pipe,
            &raw mut flags,
            std::ptr::null_mut(),
            std::ptr::null_mut(),
            std::ptr::null_mut(),
        )
    } == 0
    {
        return Err(BootstrapError::Io(last_error()));
    }
    if flags & PIPE_TYPE_MESSAGE != 0 {
        return Err(BootstrapError::Peer("message-mode pipes are not supported"));
    }
    Ok(())
}

pub(super) fn mutex_name(parent: &ParentProcess) -> Result<String, BootstrapError> {
    // Share the delivery lock with the published keyboard companion.
    let mut name = format!(
        "Local\\InputNext.Keyboard.{}.{}",
        parent.session_id,
        to_hex(&parent.logon_sid)
    );
    name.push('.');
    for unit in &parent.desktop_name {
        use std::fmt::Write as _;
        write!(name, "{unit:04x}")
            .map_err(|_| BootstrapError::Peer("could not create mutex name"))?;
    }
    Ok(name)
}

fn to_hex(bytes: &[u8]) -> String {
    const HEX: &[u8; 16] = b"0123456789abcdef";
    let mut output = String::with_capacity(bytes.len() * 2);
    for byte in bytes {
        output.push(char::from(HEX[usize::from(byte >> 4)]));
        output.push(char::from(HEX[usize::from(byte & 0x0f)]));
    }
    output
}

#[cfg(test)]
mod tests {
    use std::os::windows::io::AsRawHandle;

    use windows_sys::Win32::System::Threading::GetCurrentProcess;

    use super::{
        Arguments, BootstrapError, OsString, open_expected_parent, process_creation_time,
        process_is_alive,
    };

    #[test]
    fn accepts_the_native_endpoint_and_rejects_remote_or_malformed_names() {
        let mut arguments = [
            r"\\.\pipe\InputNext.Delivery.0123456789abcdef0123456789abcdef",
            "a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5",
            "256",
            "13794386978432",
        ]
        .map(OsString::from);
        let Ok(parsed) = Arguments::parse(&arguments) else {
            panic!("the native endpoint and session arguments should parse");
        };
        assert_eq!(parsed.nonce, [0xa5; 16]);
        assert_eq!(parsed.parent_pid, 256);
        for name in [
            r"\\other\pipe\InputNext.Delivery.0123456789abcdef0123456789abcdef",
            r"\\.\pipe\InputNext.Delivery.0123456789abcdef0",
            r"\\.\pipe\InputNext.Delivery.0123456789abcdef0123456789ABCDEF",
        ] {
            arguments[0] = OsString::from(name);
            assert!(Arguments::parse(&arguments).is_err());
        }
    }

    #[test]
    fn rejects_any_argument_count_other_than_four() {
        let four = [
            r"\\.\pipe\InputNext.Delivery.0123456789abcdef0123456789abcdef",
            "a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5",
            "256",
            "13794386978432",
        ]
        .map(OsString::from);
        assert!(Arguments::parse(&four).is_ok());

        let five = [
            r"\\.\pipe\InputNext.Delivery.0123456789abcdef0123456789abcdef",
            "a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5",
            "256",
            "13794386978432",
            "unexpected",
        ]
        .map(OsString::from);
        assert!(Arguments::parse(&five).is_err());

        let three = [
            r"\\.\pipe\InputNext.Delivery.0123456789abcdef0123456789abcdef",
            "a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5",
            "256",
        ]
        .map(OsString::from);
        assert!(Arguments::parse(&three).is_err());
    }

    #[test]
    fn binds_the_process_handle_to_the_expected_creation_time() -> Result<(), BootstrapError> {
        // SAFETY: the current process pseudo-handle is valid for GetProcessTimes.
        let creation_time = process_creation_time(unsafe { GetCurrentProcess() })?;
        let mut arguments = Arguments {
            pipe_name: String::new(),
            nonce: [0; 16],
            parent_pid: std::process::id(),
            parent_creation_time: creation_time,
        };
        let retained = open_expected_parent(&arguments)?;
        assert!(process_is_alive(retained.as_raw_handle())?);

        arguments.parent_creation_time ^= 1;
        assert!(matches!(
            open_expected_parent(&arguments),
            Err(BootstrapError::Peer(
                "parent process creation time does not match"
            ))
        ));
        Ok(())
    }
}
