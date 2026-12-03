//! Serialization of runtime and handshake frames.

use super::{
    BindingKind, Handshake, HandshakeKind, HeldUpdate, Message, Observation, WireError,
    layout::{
        CATALOGUE_RECORD_SIZE, HANDSHAKE_FIXED_SIZE, KIND_HELLO, KIND_READY, VERSION,
        canonical_message_header, expected_payload_size, handshake_payload_size, put_i16, put_i32,
        put_u16, put_u32, put_u64,
    },
};
use crate::{Action, Target};

fn write_header(
    output: &mut [u8],
    kind: u16,
    generation: u64,
    sequence: u64,
    payload_size: usize,
) -> Result<usize, WireError> {
    let total_size = super::HEADER_SIZE
        .checked_add(payload_size)
        .ok_or(WireError::FrameTooLarge { actual: usize::MAX })?;
    if total_size > super::MAX_FRAME_SIZE {
        return Err(WireError::FrameTooLarge { actual: total_size });
    }
    if output.len() < total_size {
        return Err(WireError::OutputTooSmall {
            required: total_size,
            actual: output.len(),
        });
    }
    output[..total_size].fill(0);
    output[..4].copy_from_slice(b"INDL");
    put_u16(output, 4, VERSION);
    put_u16(output, 6, kind);
    let payload_size =
        u32::try_from(payload_size).map_err(|_| WireError::FrameTooLarge { actual: total_size })?;
    put_u32(output, 8, payload_size);
    put_u64(output, 16, generation);
    put_u64(output, 24, sequence);
    Ok(total_size)
}

pub(super) fn encode_frame(message: &Message, output: &mut [u8]) -> Result<usize, WireError> {
    let (kind, generation, sequence) = canonical_message_header(message)?;
    let payload_size = expected_payload_size(kind)?;
    let total_size = write_header(output, kind, generation, sequence, payload_size)?;
    encode_payload(message, &mut output[super::HEADER_SIZE..total_size]);
    Ok(total_size)
}

pub(super) fn encode_handshake(
    handshake: &Handshake,
    output: &mut [u8],
) -> Result<usize, WireError> {
    let config = &handshake.configuration;
    let bindings = config.bindings();
    let actions = config.all_actions();
    let payload_size = handshake_payload_size(bindings.len(), actions.len());
    let kind = match handshake.kind {
        HandshakeKind::Hello => KIND_HELLO,
        HandshakeKind::Ready => KIND_READY,
    };
    let total_size = write_header(output, kind, 0, 0, payload_size)?;
    let payload = &mut output[super::HEADER_SIZE..total_size];
    payload[..16].copy_from_slice(&handshake.nonce);
    put_u16(payload, 16, config.wire_options());
    payload[18] = u8::try_from(bindings.len()).map_err(|_| WireError::InvalidField {
        field: "binding count",
    })?;
    payload[19] = u8::try_from(actions.len()).map_err(|_| WireError::InvalidField {
        field: "action count",
    })?;

    for (index, binding) in bindings.iter().enumerate() {
        let offset = HANDSHAKE_FIXED_SIZE + index * CATALOGUE_RECORD_SIZE;
        payload[offset] = binding.kind.id();
        payload[offset + 1] = u8::from(binding.touch_dependent);
        payload[offset + 2] = binding.first;
        payload[offset + 3] = binding.count;
    }
    let action_offset = HANDSHAKE_FIXED_SIZE + bindings.len() * CATALOGUE_RECORD_SIZE;
    for (index, action) in actions.iter().copied().enumerate() {
        let offset = action_offset + index * CATALOGUE_RECORD_SIZE;
        let (kind, value) = match action {
            Action::Held(Target::Key(key)) => (1, key.id()),
            Action::Held(Target::Mouse(button)) => (2, button.id()),
            Action::Wheel(direction) => (3, direction.id()),
        };
        put_u16(payload, offset, kind);
        put_u16(payload, offset + 2, value);
    }
    Ok(total_size)
}

fn encode_connection(payload: &mut [u8], connection_id: u64, captured_qpc: u64) {
    put_u64(payload, 0, connection_id);
    put_u64(payload, 8, captured_qpc);
}

fn encode_payload(message: &Message, payload: &mut [u8]) {
    match message {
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
        }
        | Message::PointerReady {
            connection_id,
            captured_qpc,
            ..
        } => encode_connection(payload, *connection_id, *captured_qpc),
        Message::Observation(observation) => encode_observation(observation, payload),
        Message::Retire { connection_id, .. } | Message::PointerLost { connection_id, .. } => {
            put_u64(payload, 0, *connection_id);
        }
        Message::Move {
            connection_id,
            captured_qpc,
            dx,
            dy,
            tap_token,
            ..
        } => {
            encode_connection(payload, *connection_id, *captured_qpc);
            put_i32(payload, 16, *dx);
            put_i32(payload, 20, *dy);
            put_u64(payload, 24, *tap_token);
        }
        Message::Scroll {
            connection_id,
            captured_qpc,
            steps,
            axis,
            ..
        } => {
            encode_connection(payload, *connection_id, *captured_qpc);
            put_i16(payload, 16, *steps);
            payload[18] = match axis {
                crate::WheelAxis::Vertical => 1,
                crate::WheelAxis::Horizontal => 2,
            };
        }
        Message::Drag {
            connection_id,
            captured_qpc,
            tap_token,
            phase,
            ..
        } => {
            encode_connection(payload, *connection_id, *captured_qpc);
            put_u64(payload, 16, *tap_token);
            payload[24] = match phase {
                crate::DragPhase::Begin => 1,
                crate::DragPhase::End => 2,
                crate::DragPhase::Cancel => 3,
            };
        }
        Message::Ping { .. }
        | Message::Pong { .. }
        | Message::Grant { .. }
        | Message::Revoke { .. }
        | Message::Reset { .. }
        | Message::Close => {}
    }
}

fn encode_observation(observation: &Observation, payload: &mut [u8]) {
    put_u64(payload, 0, observation.connection_id);
    put_u64(payload, 8, observation.captured_qpc);
    if let HeldUpdate::Replace(mask) = observation.held {
        put_u64(payload, 16, mask);
    }
    put_u64(payload, 24, observation.wheel_edges);
    if let Some(gesture) = observation.gesture {
        put_u64(payload, 32, gesture.tap_token);
    }
    payload[40] = match observation.held {
        HeldUpdate::Unchanged => 0,
        HeldUpdate::Replace(_) => 1,
        HeldUpdate::DropTouch => 2,
    };
    payload[41] = observation
        .gesture
        .map_or(BindingKind::None.id(), |gesture| gesture.kind.id());
}
