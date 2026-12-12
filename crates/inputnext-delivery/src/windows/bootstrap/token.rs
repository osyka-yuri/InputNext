#![allow(
    unsafe_code,
    reason = "Windows token queries and record decoding require FFI."
)]

use std::io;
use std::mem::size_of;
use std::os::windows::io::{AsRawHandle, FromRawHandle, OwnedHandle};

use super::BootstrapError;
use crate::windows::native::{is_wine, last_error};
use windows_sys::Win32::Foundation::{HANDLE, INVALID_HANDLE_VALUE};
use windows_sys::Win32::Security::{
    GetTokenInformation, PSID, SECURITY_MANDATORY_LABEL_AUTHORITY, SECURITY_MAX_SID_SIZE,
    TOKEN_GROUPS, TOKEN_INFORMATION_CLASS, TOKEN_MANDATORY_LABEL, TOKEN_QUERY, TOKEN_USER,
    TokenIntegrityLevel, TokenLogonSid, TokenSessionId, TokenUIAccess, TokenUser,
};
use windows_sys::Win32::System::SystemServices::SE_GROUP_LOGON_ID;
use windows_sys::Win32::System::Threading::{GetCurrentProcess, OpenProcessToken};

#[derive(Debug)]
pub(super) struct TokenIdentity {
    user_sid: Vec<u8>,
    pub(super) logon_sid: Vec<u8>,
    pub(super) session_id: u32,
}

pub(super) fn verify_peer_tokens(parent: HANDLE) -> Result<TokenIdentity, BootstrapError> {
    // SAFETY: GetCurrentProcess returns a pseudo-handle valid for OpenProcessToken.
    let current_token = process_token(unsafe { GetCurrentProcess() })?;
    let parent_token = process_token(parent)?;
    let current_handle = current_token.as_raw_handle();
    let parent_handle = parent_token.as_raw_handle();

    let current = token_identity(current_handle)?;
    let peer = token_identity(parent_handle)?;
    if current.user_sid != peer.user_sid
        || current.logon_sid != peer.logon_sid
        || current.session_id != peer.session_id
    {
        return Err(BootstrapError::Peer("parent is outside this logon session"));
    }
    verify_delivery_integrity(
        token_integrity_level(current_handle)?,
        token_integrity_level(parent_handle)?,
        ui_access_enabled(token_dword(current_handle, TokenUIAccess)?),
    )?;

    Ok(current)
}

fn ui_access_enabled(value: u32) -> bool {
    // Wine's TokenUIAccess stub returns 1 even for a null handle.
    // Honor the companion's UIAccess flag unless the probe confirms the stub.
    match value {
        0 => false,
        1 if is_wine() => !matches!(token_dword(std::ptr::null_mut(), TokenUIAccess), Ok(1)),
        _ => true,
    }
}

fn verify_delivery_integrity(
    companion_level: u32,
    parent_level: u32,
    companion_has_ui_access: bool,
) -> Result<(), BootstrapError> {
    if companion_level != parent_level {
        return Err(BootstrapError::Peer("parent integrity level differs"));
    }
    // Reject UIAccess so UIPI still limits which windows the companion can affect.
    if companion_has_ui_access {
        return Err(BootstrapError::Peer("companion has UIAccess"));
    }
    Ok(())
}

fn process_token(process: HANDLE) -> io::Result<OwnedHandle> {
    let mut token = std::ptr::null_mut();
    // SAFETY: OpenProcessToken validates the process handle and writes to the local output slot.
    if unsafe { OpenProcessToken(process, TOKEN_QUERY, &raw mut token) } == 0 {
        return Err(last_error());
    }
    if token.is_null() || token == INVALID_HANDLE_VALUE {
        return Err(io::Error::other(
            "OpenProcessToken returned an invalid handle",
        ));
    }
    // SAFETY: OpenProcessToken returned one new owned token handle.
    Ok(unsafe { OwnedHandle::from_raw_handle(token) })
}

fn token_identity(token: HANDLE) -> io::Result<TokenIdentity> {
    let user_sid = with_token_information(token, TokenUser, size_of::<TOKEN_USER>(), |user| {
        // SAFETY: the checked query initialized a complete TOKEN_USER.
        let user_record = unsafe { user.as_ptr().cast::<TOKEN_USER>().read_unaligned() };
        sid_bytes_from_buffer(user, user_record.User.Sid).map(<[u8]>::to_vec)
    })?;
    let logon_sid =
        with_token_information(token, TokenLogonSid, size_of::<TOKEN_GROUPS>(), |groups| {
            // SAFETY: the checked query initialized a complete TOKEN_GROUPS.
            let groups_record = unsafe { groups.as_ptr().cast::<TOKEN_GROUPS>().read_unaligned() };
            let logon_attribute = SE_GROUP_LOGON_ID.cast_unsigned();
            let [logon] = groups_record.Groups;
            if groups_record.GroupCount != 1
                || logon.Attributes & logon_attribute != logon_attribute
            {
                return Err(io::Error::other("token has no logon SID"));
            }
            sid_bytes_from_buffer(groups, logon.Sid).map(<[u8]>::to_vec)
        })?;

    Ok(TokenIdentity {
        user_sid,
        logon_sid,
        session_id: token_dword(token, TokenSessionId)?,
    })
}

fn token_dword(token: HANDLE, class: TOKEN_INFORMATION_CLASS) -> io::Result<u32> {
    const DWORD_BYTES: u32 = 4;
    let mut value = 0_u32;
    let mut returned = 0_u32;
    // SAFETY: both output slots are writable and each supported class returns one DWORD.
    if unsafe {
        GetTokenInformation(
            token,
            class,
            (&raw mut value).cast(),
            DWORD_BYTES,
            &raw mut returned,
        )
    } == 0
    {
        return Err(last_error());
    }
    if returned != DWORD_BYTES {
        return Err(io::Error::other("invalid token DWORD length"));
    }
    Ok(value)
}

fn token_integrity_level(token: HANDLE) -> io::Result<u32> {
    with_token_information(
        token,
        TokenIntegrityLevel,
        size_of::<TOKEN_MANDATORY_LABEL>(),
        |information| {
            // SAFETY: the checked query initialized a complete TOKEN_MANDATORY_LABEL.
            let label = unsafe {
                information
                    .as_ptr()
                    .cast::<TOKEN_MANDATORY_LABEL>()
                    .read_unaligned()
            };
            integrity_level_from_sid(sid_bytes_from_buffer(information, label.Label.Sid)?)
        },
    )
}

fn integrity_level_from_sid(sid: &[u8]) -> io::Result<u32> {
    // A mandatory label has exactly one subauthority, the integrity level RID (S-1-16-RID).
    let [1, 1, authority @ .., b0, b1, b2, b3] = sid else {
        return Err(io::Error::other("invalid token integrity SID shape"));
    };
    if authority != SECURITY_MANDATORY_LABEL_AUTHORITY.Value {
        return Err(io::Error::other("invalid token integrity SID authority"));
    }
    Ok(u32::from_le_bytes([*b0, *b1, *b2, *b3]))
}

fn with_token_information<T>(
    token: HANDLE,
    class: TOKEN_INFORMATION_CLASS,
    minimum_bytes: usize,
    read: impl FnOnce(&[u8]) -> io::Result<T>,
) -> io::Result<T> {
    const CAPACITY: u32 = 1024;
    #[repr(C, align(8))]
    struct TokenBuffer([u8; CAPACITY as usize]);

    // Decode in the original buffer to keep the returned SID pointers valid.
    let mut buffer = TokenBuffer([0; CAPACITY as usize]);
    let mut returned = 0_u32;
    // SAFETY: the field is aligned and contains CAPACITY writable bytes.
    if unsafe {
        GetTokenInformation(
            token,
            class,
            buffer.0.as_mut_ptr().cast(),
            CAPACITY,
            &raw mut returned,
        )
    } == 0
    {
        return Err(last_error());
    }
    let bytes = buffer
        .0
        .get(..returned as usize)
        .filter(|bytes| bytes.len() >= minimum_bytes)
        .ok_or_else(|| io::Error::other("invalid token information output length"))?;
    read(bytes)
}

fn sid_bytes_from_buffer(buffer: &[u8], sid: PSID) -> io::Result<&[u8]> {
    const SID_HEADER_SIZE: usize = 8;

    if sid.is_null() {
        return Err(io::Error::other("token SID is null"));
    }
    let offset = sid
        .addr()
        .checked_sub(buffer.as_ptr().addr())
        .ok_or_else(|| io::Error::other("token SID is outside its information buffer"))?;
    let sid_bytes = buffer
        .get(offset..)
        .ok_or_else(|| io::Error::other("token SID is outside its information buffer"))?;
    let header = sid_bytes
        .get(..SID_HEADER_SIZE)
        .ok_or_else(|| io::Error::other("token SID header is truncated"))?;
    if header[0] != 1 {
        return Err(io::Error::other("token SID revision is invalid"));
    }
    let length = SID_HEADER_SIZE + usize::from(header[1]) * size_of::<u32>();
    if length > SECURITY_MAX_SID_SIZE as usize {
        return Err(io::Error::other("token SID length is invalid"));
    }
    sid_bytes
        .get(..length)
        .ok_or_else(|| io::Error::other("token SID body is truncated"))
}

#[cfg(test)]
mod tests {
    use windows_sys::Win32::System::SystemServices::{
        SECURITY_MANDATORY_HIGH_RID, SECURITY_MANDATORY_MEDIUM_RID,
    };

    use super::{
        BootstrapError, GetCurrentProcess, TokenSessionId, TokenUIAccess, integrity_level_from_sid,
        is_wine, sid_bytes_from_buffer, token_dword, token_integrity_level, ui_access_enabled,
        verify_delivery_integrity, verify_peer_tokens,
    };

    const MEDIUM: u32 = SECURITY_MANDATORY_MEDIUM_RID.cast_unsigned();
    const HIGH: u32 = SECURITY_MANDATORY_HIGH_RID.cast_unsigned();

    #[test]
    fn reads_both_primary_tokens_without_desktop_interaction() -> Result<(), BootstrapError> {
        // SAFETY: the current process pseudo-handle is valid for OpenProcessToken.
        let identity = verify_peer_tokens(unsafe { GetCurrentProcess() })?;
        assert_ne!(identity.user_sid, []);
        assert_ne!(identity.logon_sid, []);
        Ok(())
    }

    #[test]
    fn admits_matching_integrity_at_standard_and_elevated_levels() {
        for level in [MEDIUM, HIGH] {
            assert!(verify_delivery_integrity(level, level, false).is_ok());
        }
    }

    #[test]
    fn rejects_integrity_mismatches_in_both_directions_and_ui_access() {
        assert!(verify_delivery_integrity(MEDIUM, HIGH, false).is_err());
        assert!(verify_delivery_integrity(HIGH, MEDIUM, false).is_err());
        assert!(verify_delivery_integrity(HIGH, HIGH, true).is_err());
    }

    #[test]
    fn rejects_unreadable_process_and_token_information() {
        let invalid_handle = std::ptr::null_mut();
        assert!(verify_peer_tokens(invalid_handle).is_err());
        assert!(token_dword(invalid_handle, TokenSessionId).is_err());
        // Wine also reports a fixed high integrity level for invalid handles.
        if let Ok(level) = token_integrity_level(invalid_handle) {
            assert!(is_wine());
            assert_eq!(level, HIGH);
        }
    }

    #[test]
    fn only_wines_constant_ui_access_result_is_ignored() {
        assert!(!ui_access_enabled(0));
        assert!(ui_access_enabled(2));
        match token_dword(std::ptr::null_mut(), TokenUIAccess) {
            Ok(value) => {
                assert!(is_wine());
                assert_eq!(value, 1);
                assert!(!ui_access_enabled(1));
            }
            Err(_) => assert!(ui_access_enabled(1)),
        }
    }

    #[test]
    fn decodes_integrity_sid_and_rejects_invalid_labels() -> std::io::Result<()> {
        let mut sid = [1, 1, 0, 0, 0, 0, 0, 16, 0, 0, 0, 0];
        for level in [0, MEDIUM, HIGH] {
            sid[8..].copy_from_slice(&level.to_le_bytes());
            assert_eq!(integrity_level_from_sid(&sid)?, level);
        }
        assert!(integrity_level_from_sid(&sid[..11]).is_err());

        let mut wrong_authority = sid;
        wrong_authority[7] = 5;
        assert!(integrity_level_from_sid(&wrong_authority).is_err());

        let mut extra_subauthority = [0; 16];
        extra_subauthority[..sid.len()].copy_from_slice(&sid);
        extra_subauthority[1] = 2;
        assert!(integrity_level_from_sid(&extra_subauthority).is_err());
        Ok(())
    }

    #[test]
    fn rejects_sid_pointers_and_bodies_outside_the_returned_buffer() {
        let buffer = [1_u8, 1, 0, 0, 0, 0, 0, 5, 0x34, 0x12];
        let sid = buffer.as_ptr().cast_mut().cast();
        assert!(sid_bytes_from_buffer(&buffer, sid).is_err());

        let outside = buffer.as_ptr().wrapping_add(buffer.len()).cast_mut().cast();
        assert!(sid_bytes_from_buffer(&buffer, outside).is_err());
    }

    #[test]
    fn reads_sid_bytes_without_reinterpretation() -> std::io::Result<()> {
        let buffer = [1_u8, 1, 0, 0, 0, 0, 0, 5, 0x34, 0x12, 0, 0];
        let sid = buffer.as_ptr().cast_mut().cast();
        assert_eq!(sid_bytes_from_buffer(&buffer, sid)?, buffer);
        Ok(())
    }
}
