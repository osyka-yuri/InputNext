//! Canonical bounded codec for the single-session keyboard pipe protocol.

use crate::keys::{KeyCode, KeyCodeError, SOURCE_COUNT, decode_route};

/// Fixed wire-header size in bytes.
pub const HEADER_SIZE: usize = 64;

/// Maximum complete frame size in bytes.
pub const MAX_FRAME_SIZE: usize = 4096;

/// Activation failed during bootstrap.
pub const REASON_BOOTSTRAP: u32 = 1;
/// Another companion holds the delivery mutex.
pub const REASON_BUSY: u32 = 2;
/// A previous owner abandoned the delivery mutex.
pub const REASON_ABANDONED_MUTEX: u32 = 3;
/// A peer violated the protocol.
pub const REASON_PROTOCOL: u32 = 5;
/// The session failed to deliver input.
pub const REASON_DELIVERY: u32 = 6;

const VERSION: u16 = 1;
const KIND_HELLO: u16 = 1;
const KIND_READY: u16 = 2;
const KIND_ERROR: u16 = 3;
const KIND_PING: u16 = 4;
const KIND_PONG: u16 = 5;
const KIND_GRANT: u16 = 6;
const KIND_REVOKE: u16 = 7;
const KIND_BASELINE: u16 = 8;
const KIND_ACTIVITY: u16 = 9;
const KIND_RETIRE: u16 = 10;
const KIND_RESET: u16 = 11;
const KIND_CLOSE: u16 = 12;
const KIND_TOUCH_LOST: u16 = 13;

/// One fully decoded protocol message.
#[derive(Clone, Debug, Eq, PartialEq)]
pub enum Message {
    /// Client hello with challenge nonce and one physical route per source.
    Hello {
        nonce: [u8; 16],
        routes: [Option<KeyCode>; SOURCE_COUNT],
    },
    /// Server accepted the challenge and route catalogue.
    Ready { nonce: [u8; 16] },
    /// Server rejected activation or reported a concise native failure.
    Error { reason: u32, native_error: u32 },
    /// Liveness challenge; the sequence is an opaque nonzero challenge value.
    Ping { challenge: u64 },
    /// Echo of a liveness challenge.
    Pong { challenge: u64 },
    /// Starts a fresh delivery generation.
    Grant { generation: u64 },
    /// Ends the matching delivery generation.
    Revoke { generation: u64 },
    /// Registers a connection in an inactive state before activity is accepted.
    Baseline {
        generation: u64,
        sequence: u64,
        connection_id: u64,
        captured_qpc: u64,
    },
    /// Atomically replaces the complete active-source mask for one connection.
    Activity {
        generation: u64,
        sequence: u64,
        connection_id: u64,
        captured_qpc: u64,
        active_mask: u32,
    },
    /// Retires exactly one previously baselined connection.
    Retire {
        generation: u64,
        sequence: u64,
        connection_id: u64,
    },
    /// Releases only the connection's touchpad click sources (bits 16 through 18).
    TouchLost {
        generation: u64,
        sequence: u64,
        connection_id: u64,
    },
    /// Clears every active source in the current generation.
    Reset { generation: u64 },
    /// Closes the protocol session.
    Close,
}

/// Failure while validating or decoding a wire frame.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum WireError {
    /// The complete frame exceeds the protocol's fixed bound.
    FrameTooLarge { actual: usize },
    /// The supplied frame is shorter or longer than its declared exact size.
    FrameLengthMismatch { expected: usize, actual: usize },
    /// The header magic is not `INKB`.
    InvalidMagic,
    /// The frame version is unsupported.
    UnsupportedVersion { actual: u16 },
    /// The message kind is unknown.
    UnknownKind { kind: u16 },
    /// The declared payload size does not match that message's canonical size.
    InvalidPayloadLength {
        kind: u16,
        declared: usize,
        expected: usize,
    },
    /// A reserved or unused header byte is nonzero.
    NonZeroReserved,
    /// A message field has a zero, out-of-range, or otherwise noncanonical value.
    InvalidField { field: &'static str },
    /// A route contains a scan code outside the accepted physical-key catalogue.
    InvalidKeyCode { id: u16 },
}

/// Writes one canonical frame into a fixed, caller-owned bounded buffer.
///
/// The returned length is the number of initialized frame bytes. Remaining output bytes are untouched.
///
/// # Errors
///
/// Returns [`WireError`] if message fields are not canonical or the encoded frame exceeds its
/// fixed bound.
pub fn encode_frame(
    message: &Message,
    output: &mut [u8; MAX_FRAME_SIZE],
) -> Result<usize, WireError> {
    let (kind, generation, sequence) = message_header(message)?;
    let payload_size = expected_payload_size(kind)?;
    let total_size = HEADER_SIZE + payload_size;
    if total_size > MAX_FRAME_SIZE {
        return Err(WireError::FrameTooLarge { actual: total_size });
    }

    output[..total_size].fill(0);
    output[0..4].copy_from_slice(b"INKB");
    put_u16(output, 4, VERSION);
    put_u16(output, 6, kind);
    let payload_size_u32 =
        u32::try_from(payload_size).map_err(|_| WireError::FrameTooLarge { actual: total_size })?;
    put_u32(output, 8, payload_size_u32);
    put_u64(output, 16, generation);
    put_u64(output, 24, sequence);
    encode_payload(message, &mut output[HEADER_SIZE..total_size]);
    Ok(total_size)
}

/// Validates a fixed header and returns its bounded canonical payload size.
///
/// Call this before reading a frame body from an IPC stream, so untrusted length values never drive
/// allocation.
///
/// # Errors
///
/// Returns [`WireError`] when the header has an unsupported version, reserved bytes, unknown kind,
/// or a noncanonical or out-of-bound payload size.
pub fn payload_len_from_header(header: &[u8; HEADER_SIZE]) -> Result<usize, WireError> {
    if &header[0..4] != b"INKB" {
        return Err(WireError::InvalidMagic);
    }
    let version = get_u16(header, 4);
    if version != VERSION {
        return Err(WireError::UnsupportedVersion { actual: version });
    }
    if header[12..16].iter().any(|byte| *byte != 0)
        || header[32..HEADER_SIZE].iter().any(|byte| *byte != 0)
    {
        return Err(WireError::NonZeroReserved);
    }

    let kind = get_u16(header, 6);
    let expected = expected_payload_size(kind)?;
    let declared = get_u32(header, 8) as usize;
    if declared > MAX_FRAME_SIZE - HEADER_SIZE {
        return Err(WireError::FrameTooLarge {
            actual: declared.saturating_add(HEADER_SIZE),
        });
    }
    if declared != expected {
        return Err(WireError::InvalidPayloadLength {
            kind,
            declared,
            expected,
        });
    }
    Ok(declared)
}

/// Decodes one complete exact-size frame without allocating.
///
/// # Errors
///
/// Returns [`WireError`] when framing, reserved bytes, fields, or route identifiers are invalid.
pub fn decode_frame(frame: &[u8]) -> Result<Message, WireError> {
    if frame.len() > MAX_FRAME_SIZE {
        return Err(WireError::FrameTooLarge {
            actual: frame.len(),
        });
    }
    if frame.len() < HEADER_SIZE {
        return Err(WireError::FrameLengthMismatch {
            expected: HEADER_SIZE,
            actual: frame.len(),
        });
    }

    let header: &[u8; HEADER_SIZE] =
        frame[..HEADER_SIZE]
            .try_into()
            .map_err(|_| WireError::FrameLengthMismatch {
                expected: HEADER_SIZE,
                actual: frame.len(),
            })?;
    let payload_size = payload_len_from_header(header)?;
    let expected_size = HEADER_SIZE + payload_size;
    if frame.len() != expected_size {
        return Err(WireError::FrameLengthMismatch {
            expected: expected_size,
            actual: frame.len(),
        });
    }

    let kind = get_u16(header, 6);
    let generation = get_u64(header, 16);
    let sequence = get_u64(header, 24);
    let payload = &frame[HEADER_SIZE..];
    decode_message(kind, generation, sequence, payload)
}

fn message_header(message: &Message) -> Result<(u16, u64, u64), WireError> {
    match message {
        Message::Hello { .. } => Ok((KIND_HELLO, 0, 0)),
        Message::Ready { .. } => Ok((KIND_READY, 0, 0)),
        Message::Error { reason, .. } => {
            validate_error_reason(*reason)?;
            Ok((KIND_ERROR, 0, 0))
        }
        Message::Ping { challenge } | Message::Pong { challenge } if *challenge > 0 => Ok((
            if matches!(message, Message::Ping { .. }) {
                KIND_PING
            } else {
                KIND_PONG
            },
            0,
            *challenge,
        )),
        Message::Ping { .. } | Message::Pong { .. } => {
            Err(WireError::InvalidField { field: "challenge" })
        }
        Message::Grant { generation } if *generation > 0 => Ok((KIND_GRANT, *generation, 0)),
        Message::Revoke { generation } if *generation > 0 => Ok((KIND_REVOKE, *generation, 0)),
        Message::Baseline {
            generation,
            sequence,
            connection_id,
            captured_qpc,
        } if *generation > 0 && *sequence > 0 && *connection_id > 0 && *captured_qpc > 0 => {
            Ok((KIND_BASELINE, *generation, *sequence))
        }
        Message::Baseline { .. } => Err(WireError::InvalidField { field: "baseline" }),
        Message::Activity {
            generation,
            sequence,
            connection_id,
            captured_qpc,
            active_mask,
        } if *generation > 0
            && *sequence > 0
            && *connection_id > 0
            && *captured_qpc > 0
            && valid_mask(*active_mask) =>
        {
            Ok((KIND_ACTIVITY, *generation, *sequence))
        }
        Message::Activity { .. } => Err(WireError::InvalidField { field: "activity" }),
        Message::Retire {
            generation,
            sequence,
            connection_id,
        } if *generation > 0 && *sequence > 0 && *connection_id > 0 => {
            Ok((KIND_RETIRE, *generation, *sequence))
        }
        Message::Retire { .. } => Err(WireError::InvalidField { field: "retire" }),
        Message::TouchLost {
            generation,
            sequence,
            connection_id,
        } if *generation > 0 && *sequence > 0 && *connection_id > 0 => {
            Ok((KIND_TOUCH_LOST, *generation, *sequence))
        }
        Message::TouchLost { .. } => Err(WireError::InvalidField {
            field: "touch_lost",
        }),
        Message::Reset { generation } if *generation > 0 => Ok((KIND_RESET, *generation, 0)),
        Message::Grant { .. } | Message::Revoke { .. } | Message::Reset { .. } => {
            Err(WireError::InvalidField {
                field: "generation",
            })
        }
        Message::Close => Ok((KIND_CLOSE, 0, 0)),
    }
}

fn expected_payload_size(kind: u16) -> Result<usize, WireError> {
    match kind {
        KIND_HELLO => Ok(16 + SOURCE_COUNT * 2),
        KIND_READY => Ok(16),
        KIND_ERROR | KIND_RETIRE | KIND_TOUCH_LOST => Ok(8),
        KIND_PING | KIND_PONG | KIND_GRANT | KIND_REVOKE | KIND_RESET | KIND_CLOSE => Ok(0),
        KIND_BASELINE | KIND_ACTIVITY => Ok(20),
        _ => Err(WireError::UnknownKind { kind }),
    }
}

fn encode_payload(message: &Message, payload: &mut [u8]) {
    match message {
        Message::Hello { nonce, routes } => {
            payload[..16].copy_from_slice(nonce);
            for (index, route) in routes.iter().enumerate() {
                put_u16(payload, 16 + index * 2, route.map_or(0, KeyCode::id));
            }
        }
        Message::Ready { nonce } => payload.copy_from_slice(nonce),
        Message::Error {
            reason,
            native_error,
        } => {
            put_u32(payload, 0, *reason);
            put_u32(payload, 4, *native_error);
        }
        Message::Baseline {
            connection_id,
            captured_qpc,
            ..
        } => {
            put_u64(payload, 0, *connection_id);
            put_u64(payload, 8, *captured_qpc);
            put_u32(payload, 16, 0);
        }
        Message::Activity {
            connection_id,
            captured_qpc,
            active_mask,
            ..
        } => {
            put_u64(payload, 0, *connection_id);
            put_u64(payload, 8, *captured_qpc);
            put_u32(payload, 16, *active_mask);
        }
        Message::Retire { connection_id, .. } | Message::TouchLost { connection_id, .. } => {
            put_u64(payload, 0, *connection_id);
        }
        Message::Ping { .. }
        | Message::Pong { .. }
        | Message::Grant { .. }
        | Message::Revoke { .. }
        | Message::Reset { .. }
        | Message::Close => {}
    }
}

#[allow(
    clippy::too_many_lines,
    reason = "A single bounded dispatch keeps per-kind canonical field checks together."
)]
fn decode_message(
    kind: u16,
    generation: u64,
    sequence: u64,
    payload: &[u8],
) -> Result<Message, WireError> {
    let message = match kind {
        KIND_HELLO => {
            require_zero("generation", generation)?;
            require_zero("sequence", sequence)?;
            let mut nonce = [0; 16];
            nonce.copy_from_slice(&payload[..16]);
            let mut routes = [None; SOURCE_COUNT];
            for (index, route) in routes.iter_mut().enumerate() {
                *route = decode_route(get_u16(payload, 16 + index * 2))
                    .map_err(|KeyCodeError { id }| WireError::InvalidKeyCode { id })?;
            }
            Message::Hello { nonce, routes }
        }
        KIND_READY => {
            require_zero("generation", generation)?;
            require_zero("sequence", sequence)?;
            let mut nonce = [0; 16];
            nonce.copy_from_slice(payload);
            Message::Ready { nonce }
        }
        KIND_ERROR => {
            require_zero("generation", generation)?;
            require_zero("sequence", sequence)?;
            let reason = get_u32(payload, 0);
            validate_error_reason(reason)?;
            Message::Error {
                reason,
                native_error: get_u32(payload, 4),
            }
        }
        KIND_PING | KIND_PONG => {
            require_zero("generation", generation)?;
            if sequence == 0 {
                return Err(WireError::InvalidField { field: "challenge" });
            }
            if kind == KIND_PING {
                Message::Ping {
                    challenge: sequence,
                }
            } else {
                Message::Pong {
                    challenge: sequence,
                }
            }
        }
        KIND_GRANT | KIND_REVOKE | KIND_RESET => {
            require_nonzero("generation", generation)?;
            require_zero("sequence", sequence)?;
            match kind {
                KIND_GRANT => Message::Grant { generation },
                KIND_REVOKE => Message::Revoke { generation },
                _ => Message::Reset { generation },
            }
        }
        KIND_BASELINE | KIND_ACTIVITY => {
            require_nonzero("generation", generation)?;
            require_nonzero("sequence", sequence)?;
            let connection_id = get_u64(payload, 0);
            let captured_qpc = get_u64(payload, 8);
            let active_mask = get_u32(payload, 16);
            require_nonzero("connection_id", connection_id)?;
            require_nonzero("captured_qpc", captured_qpc)?;
            if kind == KIND_BASELINE {
                if active_mask != 0 {
                    return Err(WireError::InvalidField {
                        field: "baseline active mask",
                    });
                }
                Message::Baseline {
                    generation,
                    sequence,
                    connection_id,
                    captured_qpc,
                }
            } else {
                if !valid_mask(active_mask) {
                    return Err(WireError::InvalidField {
                        field: "activity active mask",
                    });
                }
                Message::Activity {
                    generation,
                    sequence,
                    connection_id,
                    captured_qpc,
                    active_mask,
                }
            }
        }
        KIND_RETIRE => {
            require_nonzero("generation", generation)?;
            require_nonzero("sequence", sequence)?;
            let connection_id = get_u64(payload, 0);
            require_nonzero("connection_id", connection_id)?;
            Message::Retire {
                generation,
                sequence,
                connection_id,
            }
        }
        KIND_TOUCH_LOST => {
            require_nonzero("generation", generation)?;
            require_nonzero("sequence", sequence)?;
            let connection_id = get_u64(payload, 0);
            require_nonzero("connection_id", connection_id)?;
            Message::TouchLost {
                generation,
                sequence,
                connection_id,
            }
        }
        KIND_CLOSE => {
            require_zero("generation", generation)?;
            require_zero("sequence", sequence)?;
            Message::Close
        }
        _ => return Err(WireError::UnknownKind { kind }),
    };

    Ok(message)
}

const fn valid_mask(mask: u32) -> bool {
    mask & !((1_u32 << SOURCE_COUNT) - 1) == 0
}

fn validate_error_reason(reason: u32) -> Result<(), WireError> {
    // Wire v1 accepts the retired reason 4.
    if (REASON_BOOTSTRAP..=REASON_DELIVERY).contains(&reason) {
        Ok(())
    } else {
        Err(WireError::InvalidField { field: "reason" })
    }
}

fn require_zero(field: &'static str, value: u64) -> Result<(), WireError> {
    if value == 0 {
        Ok(())
    } else {
        Err(WireError::InvalidField { field })
    }
}

fn require_nonzero(field: &'static str, value: u64) -> Result<(), WireError> {
    if value > 0 {
        Ok(())
    } else {
        Err(WireError::InvalidField { field })
    }
}

fn get_u16(bytes: &[u8], offset: usize) -> u16 {
    u16::from_le_bytes([bytes[offset], bytes[offset + 1]])
}

fn get_u32(bytes: &[u8], offset: usize) -> u32 {
    u32::from_le_bytes([
        bytes[offset],
        bytes[offset + 1],
        bytes[offset + 2],
        bytes[offset + 3],
    ])
}

fn get_u64(bytes: &[u8], offset: usize) -> u64 {
    u64::from_le_bytes([
        bytes[offset],
        bytes[offset + 1],
        bytes[offset + 2],
        bytes[offset + 3],
        bytes[offset + 4],
        bytes[offset + 5],
        bytes[offset + 6],
        bytes[offset + 7],
    ])
}

fn put_u16(bytes: &mut [u8], offset: usize, value: u16) {
    bytes[offset..offset + 2].copy_from_slice(&value.to_le_bytes());
}

fn put_u32(bytes: &mut [u8], offset: usize, value: u32) {
    bytes[offset..offset + 4].copy_from_slice(&value.to_le_bytes());
}

fn put_u64(bytes: &mut [u8], offset: usize, value: u64) {
    bytes[offset..offset + 8].copy_from_slice(&value.to_le_bytes());
}

#[cfg(test)]
mod tests;
