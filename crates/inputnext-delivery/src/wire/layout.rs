//! Framing, layout, and canonical field validation shared by both codecs.

use super::{DragPhase, MAX_ACTIONS, MAX_BINDINGS, Message, WireError};
use crate::targets::valid_scroll_steps;

pub(super) const VERSION: u16 = 1;
pub(super) const KIND_HELLO: u16 = 1;
pub(super) const KIND_READY: u16 = 2;
pub(super) const KIND_ERROR: u16 = 3;
pub(super) const KIND_PING: u16 = 4;
pub(super) const KIND_PONG: u16 = 5;
pub(super) const KIND_GRANT: u16 = 6;
pub(super) const KIND_REVOKE: u16 = 7;
pub(super) const KIND_BASELINE: u16 = 8;
pub(super) const KIND_OBSERVATION: u16 = 9;
pub(super) const KIND_RETIRE: u16 = 10;
pub(super) const KIND_RESET: u16 = 11;
pub(super) const KIND_CLOSE: u16 = 12;
pub(super) const KIND_POINTER_READY: u16 = 13;
pub(super) const KIND_POINTER_LOST: u16 = 14;
pub(super) const KIND_MOVE: u16 = 15;
pub(super) const KIND_SCROLL: u16 = 16;
pub(super) const KIND_DRAG: u16 = 17;
const MAX_MOVE_DELTA: i32 = 1920;

pub(super) const OPTION_POINTER: u16 = 1 << 0;
pub(super) const OPTION_SCROLL: u16 = 1 << 1;
pub(super) const OPTION_DRAG: u16 = 1 << 2;
pub(super) const OPTIONS_MASK: u16 = OPTION_POINTER | OPTION_SCROLL | OPTION_DRAG;

pub const HEADER_SIZE: usize = 64;
pub const MAX_FRAME_SIZE: usize = 4096;
pub(super) const HANDSHAKE_FIXED_SIZE: usize = 20;
pub(super) const CATALOGUE_RECORD_SIZE: usize = 4;
const HANDSHAKE_MAX_SIZE: usize = handshake_payload_size(MAX_BINDINGS, MAX_ACTIONS);

pub(super) const fn handshake_payload_size(binding_count: usize, action_count: usize) -> usize {
    HANDSHAKE_FIXED_SIZE + CATALOGUE_RECORD_SIZE * (binding_count + action_count)
}

pub(super) fn canonical_message_header(message: &Message) -> Result<(u16, u64, u64), WireError> {
    match *message {
        Message::Error { reason, .. } => {
            validate_error_reason(reason)?;
            Ok((KIND_ERROR, 0, 0))
        }
        Message::Ping { challenge } | Message::Pong { challenge } => {
            require_nonzero("challenge", challenge)?;
            let kind = if matches!(message, Message::Ping { .. }) {
                KIND_PING
            } else {
                KIND_PONG
            };
            Ok((kind, 0, challenge))
        }
        Message::Grant { generation }
        | Message::Revoke { generation }
        | Message::Reset { generation } => {
            require_nonzero("generation", generation)?;
            let kind = match message {
                Message::Grant { .. } => KIND_GRANT,
                Message::Revoke { .. } => KIND_REVOKE,
                _ => KIND_RESET,
            };
            Ok((kind, generation, 0))
        }
        Message::Close => Ok((KIND_CLOSE, 0, 0)),
        Message::Observation(observation) => {
            observation.validate()?;
            Ok((
                KIND_OBSERVATION,
                observation.generation,
                observation.sequence,
            ))
        }
        Message::Baseline {
            generation,
            sequence,
            connection_id,
            captured_qpc,
        }
        | Message::PointerReady {
            generation,
            sequence,
            connection_id,
            captured_qpc,
        } => {
            require_nonzero("captured_qpc", captured_qpc)?;
            let kind = if matches!(message, Message::Baseline { .. }) {
                KIND_BASELINE
            } else {
                KIND_POINTER_READY
            };
            connection_header(kind, generation, sequence, connection_id)
        }
        Message::Retire {
            generation,
            sequence,
            connection_id,
        }
        | Message::PointerLost {
            generation,
            sequence,
            connection_id,
        } => {
            let kind = if matches!(message, Message::Retire { .. }) {
                KIND_RETIRE
            } else {
                KIND_POINTER_LOST
            };
            connection_header(kind, generation, sequence, connection_id)
        }
        Message::Move { .. } | Message::Scroll { .. } | Message::Drag { .. } => {
            pointer_action_header(message)
        }
    }
}

fn pointer_action_header(message: &Message) -> Result<(u16, u64, u64), WireError> {
    match *message {
        Message::Move {
            generation,
            sequence,
            connection_id,
            captured_qpc,
            dx,
            dy,
            ..
        } => {
            require_nonzero("captured_qpc", captured_qpc)?;
            let bounds = -MAX_MOVE_DELTA..=MAX_MOVE_DELTA;
            if (dx == 0 && dy == 0) || !bounds.contains(&dx) || !bounds.contains(&dy) {
                return Err(WireError::InvalidField { field: "move" });
            }
            connection_header(KIND_MOVE, generation, sequence, connection_id)
        }
        Message::Scroll {
            generation,
            sequence,
            connection_id,
            captured_qpc,
            steps,
            ..
        } => {
            require_nonzero("captured_qpc", captured_qpc)?;
            if !valid_scroll_steps(steps) {
                return Err(WireError::InvalidField {
                    field: "scroll steps",
                });
            }
            connection_header(KIND_SCROLL, generation, sequence, connection_id)
        }
        Message::Drag {
            generation,
            sequence,
            connection_id,
            captured_qpc,
            tap_token,
            phase,
        } => {
            require_nonzero("tap_token", tap_token)?;
            if (phase == DragPhase::Begin) != (captured_qpc != 0) {
                return Err(WireError::InvalidField {
                    field: "drag timestamp",
                });
            }
            connection_header(KIND_DRAG, generation, sequence, connection_id)
        }
        _ => Err(WireError::WrongFrameClass),
    }
}

fn connection_header(
    kind: u16,
    generation: u64,
    sequence: u64,
    connection_id: u64,
) -> Result<(u16, u64, u64), WireError> {
    require_nonzero("generation", generation)?;
    require_nonzero("sequence", sequence)?;
    require_nonzero("connection_id", connection_id)?;
    Ok((kind, generation, sequence))
}

pub(super) fn expected_payload_size(kind: u16) -> Result<usize, WireError> {
    match kind {
        KIND_HELLO | KIND_READY => Err(WireError::InvalidField {
            field: "variable handshake length",
        }),
        KIND_ERROR | KIND_RETIRE | KIND_POINTER_LOST => Ok(8),
        KIND_BASELINE | KIND_POINTER_READY => Ok(16),
        KIND_OBSERVATION => Ok(42),
        KIND_MOVE => Ok(32),
        KIND_SCROLL => Ok(19),
        KIND_DRAG => Ok(25),
        KIND_PING | KIND_PONG | KIND_GRANT | KIND_REVOKE | KIND_RESET | KIND_CLOSE => Ok(0),
        _ => Err(WireError::UnknownKind { kind }),
    }
}

pub(super) fn payload_len_from_header(header: &[u8; HEADER_SIZE]) -> Result<usize, WireError> {
    if &header[0..4] != b"INDL" {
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
    let declared = usize::try_from(get_u32(header, 8))
        .map_err(|_| WireError::FrameTooLarge { actual: usize::MAX })?;
    if declared > MAX_FRAME_SIZE - HEADER_SIZE {
        return Err(WireError::FrameTooLarge {
            actual: declared.saturating_add(HEADER_SIZE),
        });
    }

    if matches!(kind, KIND_HELLO | KIND_READY) {
        if !(HANDSHAKE_FIXED_SIZE..=HANDSHAKE_MAX_SIZE).contains(&declared)
            || !(declared - HANDSHAKE_FIXED_SIZE).is_multiple_of(CATALOGUE_RECORD_SIZE)
        {
            return Err(WireError::InvalidPayloadLength {
                kind,
                declared,
                expected: HANDSHAKE_FIXED_SIZE,
            });
        }
        return Ok(declared);
    }

    let expected = expected_payload_size(kind)?;
    if declared != expected {
        return Err(WireError::InvalidPayloadLength {
            kind,
            declared,
            expected,
        });
    }
    Ok(declared)
}

fn validate_error_reason(reason: u32) -> Result<(), WireError> {
    if (1..=5).contains(&reason) {
        Ok(())
    } else {
        Err(WireError::InvalidField { field: "reason" })
    }
}

pub(super) fn require_zero(field: &'static str, value: u64) -> Result<(), WireError> {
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

pub(super) fn get_u16(bytes: &[u8], offset: usize) -> u16 {
    u16::from_le_bytes([bytes[offset], bytes[offset + 1]])
}

pub(super) fn get_u32(bytes: &[u8], offset: usize) -> u32 {
    u32::from_le_bytes([
        bytes[offset],
        bytes[offset + 1],
        bytes[offset + 2],
        bytes[offset + 3],
    ])
}

pub(super) fn get_i32(bytes: &[u8], offset: usize) -> i32 {
    i32::from_le_bytes([
        bytes[offset],
        bytes[offset + 1],
        bytes[offset + 2],
        bytes[offset + 3],
    ])
}

pub(super) fn get_i16(bytes: &[u8], offset: usize) -> i16 {
    i16::from_le_bytes([bytes[offset], bytes[offset + 1]])
}

pub(super) fn get_u64(bytes: &[u8], offset: usize) -> u64 {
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

pub(super) fn put_u16(bytes: &mut [u8], offset: usize, value: u16) {
    bytes[offset..offset + 2].copy_from_slice(&value.to_le_bytes());
}

pub(super) fn put_u32(bytes: &mut [u8], offset: usize, value: u32) {
    bytes[offset..offset + 4].copy_from_slice(&value.to_le_bytes());
}

pub(super) fn put_i16(bytes: &mut [u8], offset: usize, value: i16) {
    bytes[offset..offset + 2].copy_from_slice(&value.to_le_bytes());
}

pub(super) fn put_i32(bytes: &mut [u8], offset: usize, value: i32) {
    bytes[offset..offset + 4].copy_from_slice(&value.to_le_bytes());
}

pub(super) fn put_u64(bytes: &mut [u8], offset: usize, value: u64) {
    bytes[offset..offset + 8].copy_from_slice(&value.to_le_bytes());
}
