//! Canonical bounded codec and immutable catalogue for the companion protocol.

use crate::{DragPhase, WheelAxis};

pub use crate::targets::Action;

mod catalogue;
mod decode;
mod encode;
mod layout;

#[cfg(test)]
mod tests;

pub use catalogue::{
    Binding, BindingKind, Gesture, Handshake, HandshakeKind, HeldUpdate, INDEXED_GESTURE_ID_BASE,
    INDEXED_GESTURE_ID_LAST, IndexedGestureIndex, MAX_ACTIONS, MAX_BINDINGS, Observation,
    SessionConfiguration,
};
pub use layout::{HEADER_SIZE, MAX_FRAME_SIZE};

/// Failure while validating or decoding a wire frame or catalogue.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum WireError {
    /// The complete frame exceeds the protocol's fixed bound.
    FrameTooLarge { actual: usize },
    /// The output buffer cannot hold the canonical encoded frame.
    OutputTooSmall { required: usize, actual: usize },
    /// The supplied frame is shorter or longer than its declared exact size.
    FrameLengthMismatch { expected: usize, actual: usize },
    /// The header magic is not INDL.
    InvalidMagic,
    /// The frame version is unsupported.
    UnsupportedVersion { actual: u16 },
    /// The message kind is unknown.
    UnknownKind { kind: u16 },
    /// A runtime decoder was given a startup handshake or vice versa.
    WrongFrameClass,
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
    /// An action contains a scan code outside the accepted physical-key catalogue.
    InvalidKeyCode { id: u16 },
    /// An action contains an unknown action tag.
    InvalidActionKind { kind: u16 },
    /// A binding descriptor contains an unknown binding tag.
    InvalidBindingKind { kind: u8 },
    /// An action contains an unsupported mouse-button identifier.
    InvalidMouseButton { id: u16 },
    /// An action contains an unsupported wheel direction identifier.
    InvalidWheelDirection { id: u16 },
}

/// Activation failed during bootstrap.
pub const REASON_BOOTSTRAP: u32 = 1;
/// Another companion holds the delivery mutex.
pub const REASON_BUSY: u32 = 2;
/// A previous owner abandoned the delivery mutex.
pub const REASON_ABANDONED_MUTEX: u32 = 3;
/// A peer violated the protocol.
pub const REASON_PROTOCOL: u32 = 4;
/// The session failed to deliver input.
pub const REASON_DELIVERY: u32 = 5;

/// One fully decoded operational protocol message. Startup handshake types are separate.
#[derive(Clone, Debug, Eq, PartialEq)]
pub enum Message {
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
    /// Registers a connection in an inactive state before observations are accepted.
    Baseline {
        generation: u64,
        sequence: u64,
        connection_id: u64,
        captured_qpc: u64,
    },
    /// Replaces held rule state and/or carries wheel and gesture edges for a connection.
    Observation(Observation),
    /// Retires exactly one previously baselined connection.
    Retire {
        generation: u64,
        sequence: u64,
        connection_id: u64,
    },
    /// Ends a generation and clears its connection baselines. A new grant is required.
    Reset { generation: u64 },
    /// Closes the protocol session.
    Close,
    /// Registers a neutral pointer baseline for a connection.
    PointerReady {
        generation: u64,
        sequence: u64,
        connection_id: u64,
        captured_qpc: u64,
    },
    /// Invalidates pointer state for one connection.
    PointerLost {
        generation: u64,
        sequence: u64,
        connection_id: u64,
    },
    /// Relative pointer movement observed on one connection.
    Move {
        generation: u64,
        sequence: u64,
        connection_id: u64,
        captured_qpc: u64,
        dx: i32,
        dy: i32,
        tap_token: u64,
    },
    /// Whole wheel detents from a touchpad scroll.
    Scroll {
        generation: u64,
        sequence: u64,
        connection_id: u64,
        captured_qpc: u64,
        steps: i16,
        axis: WheelAxis,
    },
    /// Starts or terminates a token-authorized tap-to-drag gesture.
    Drag {
        generation: u64,
        sequence: u64,
        connection_id: u64,
        captured_qpc: u64,
        tap_token: u64,
        phase: DragPhase,
    },
}

/// Writes one canonical v1 operational frame into a caller-owned buffer.
///
/// The returned length is the number of initialized frame bytes. Remaining output bytes are untouched.
///
/// # Errors
///
/// Returns [`WireError`] if message fields are not canonical or the buffer is too small.
pub fn encode_frame(message: &Message, output: &mut [u8]) -> Result<usize, WireError> {
    encode::encode_frame(message, output)
}

/// Encodes a Hello or Ready startup frame with an exact variable-length catalogue body.
///
/// # Errors
///
/// Returns [`WireError`] if the output buffer is too small or the frame is not canonical.
pub fn encode_handshake(handshake: &Handshake, output: &mut [u8]) -> Result<usize, WireError> {
    encode::encode_handshake(handshake, output)
}

/// Validates a fixed header and returns its bounded canonical payload size.
///
/// For Hello and Ready this validates the bounded descriptor/action shape.
/// [`decode_handshake`] verifies the exact counts after reading the payload.
///
/// # Errors
///
/// Returns [`WireError`] when framing, reserved bytes, the kind, or payload bounds are invalid.
pub fn payload_len_from_header(header: &[u8; HEADER_SIZE]) -> Result<usize, WireError> {
    layout::payload_len_from_header(header)
}

/// Decodes one complete operational frame without allocating.
///
/// # Errors
///
/// Returns [`WireError`] when framing or runtime fields are invalid.
pub fn decode_frame(frame: &[u8]) -> Result<Message, WireError> {
    decode::decode_frame(frame)
}

/// Decodes one complete Hello or Ready startup frame without allocating.
///
/// # Errors
///
/// Returns [`WireError`] when framing, catalogue counts, fields, or canonical order are invalid.
pub fn decode_handshake(frame: &[u8]) -> Result<Handshake, WireError> {
    decode::decode_handshake(frame)
}
