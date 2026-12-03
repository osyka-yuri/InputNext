//! Decoding and canonical validation of runtime and handshake frames.

use super::{
    Binding, BindingKind, DragPhase, Gesture, Handshake, HandshakeKind, HeldUpdate, Message,
    Observation, SessionConfiguration, WheelAxis, WireError,
    layout::{
        CATALOGUE_RECORD_SIZE, HANDSHAKE_FIXED_SIZE, KIND_BASELINE, KIND_CLOSE, KIND_DRAG,
        KIND_ERROR, KIND_GRANT, KIND_HELLO, KIND_MOVE, KIND_OBSERVATION, KIND_PING,
        KIND_POINTER_LOST, KIND_POINTER_READY, KIND_PONG, KIND_READY, KIND_RESET, KIND_RETIRE,
        KIND_REVOKE, KIND_SCROLL, OPTION_DRAG, OPTION_POINTER, OPTION_SCROLL, OPTIONS_MASK,
        canonical_message_header, get_i16, get_i32, get_u16, get_u32, get_u64,
        handshake_payload_size, payload_len_from_header, require_zero,
    },
};
use crate::keys::KeyCode;
use crate::{Action, MouseButton, Target, WheelDirection};

pub(super) fn decode_frame(frame: &[u8]) -> Result<Message, WireError> {
    let (kind, generation, sequence, payload) = split_frame(frame)?;
    if matches!(kind, KIND_HELLO | KIND_READY) {
        return Err(WireError::WrongFrameClass);
    }
    decode_message(kind, generation, sequence, payload)
}

pub(super) fn decode_handshake(frame: &[u8]) -> Result<Handshake, WireError> {
    let (kind, generation, sequence, payload) = split_frame(frame)?;
    let handshake_kind = match kind {
        KIND_HELLO => HandshakeKind::Hello,
        KIND_READY => HandshakeKind::Ready,
        _ => return Err(WireError::WrongFrameClass),
    };
    require_zero("generation", generation)?;
    require_zero("sequence", sequence)?;

    let options = get_u16(payload, 16);
    if options & !OPTIONS_MASK != 0 {
        return Err(WireError::InvalidField {
            field: "handshake options",
        });
    }
    let binding_count = usize::from(payload[18]);
    let action_count = usize::from(payload[19]);
    let expected = handshake_payload_size(binding_count, action_count);
    if binding_count > super::MAX_BINDINGS || action_count > super::MAX_ACTIONS {
        return Err(WireError::InvalidField {
            field: "catalogue capacity",
        });
    }
    if payload.len() != expected {
        return Err(WireError::InvalidPayloadLength {
            kind,
            declared: payload.len(),
            expected,
        });
    }

    let mut nonce = [0; 16];
    nonce.copy_from_slice(&payload[..16]);
    let mut bindings = [Binding::EMPTY; super::MAX_BINDINGS];
    for (index, binding) in bindings[..binding_count].iter_mut().enumerate() {
        let offset = HANDSHAKE_FIXED_SIZE + index * CATALOGUE_RECORD_SIZE;
        let kind_id = payload[offset];
        let kind = BindingKind::from_id(kind_id)
            .filter(|kind| *kind != BindingKind::None)
            .ok_or(WireError::InvalidBindingKind { kind: kind_id })?;
        let flags = payload[offset + 1];
        if flags & !1 != 0 {
            return Err(WireError::InvalidField {
                field: "binding flags",
            });
        }
        *binding = Binding {
            kind,
            touch_dependent: flags & 1 != 0,
            first: payload[offset + 2],
            count: payload[offset + 3],
        };
    }

    let mut actions = [Action::Wheel(WheelDirection::Up); super::MAX_ACTIONS];
    let action_start = HANDSHAKE_FIXED_SIZE + CATALOGUE_RECORD_SIZE * binding_count;
    for (index, action) in actions[..action_count].iter_mut().enumerate() {
        let offset = action_start + index * CATALOGUE_RECORD_SIZE;
        let kind = get_u16(payload, offset);
        let value = get_u16(payload, offset + 2);
        *action = decode_action(kind, value)?;
    }

    let configuration = SessionConfiguration::new(
        &bindings[..binding_count],
        &actions[..action_count],
        options & OPTION_POINTER != 0,
        options & OPTION_SCROLL != 0,
        options & OPTION_DRAG != 0,
    )?;
    Ok(Handshake {
        kind: handshake_kind,
        nonce,
        configuration,
    })
}

fn split_frame(frame: &[u8]) -> Result<(u16, u64, u64, &[u8]), WireError> {
    if frame.len() > super::MAX_FRAME_SIZE {
        return Err(WireError::FrameTooLarge {
            actual: frame.len(),
        });
    }
    if frame.len() < super::HEADER_SIZE {
        return Err(WireError::FrameLengthMismatch {
            expected: super::HEADER_SIZE,
            actual: frame.len(),
        });
    }
    let header: &[u8; super::HEADER_SIZE] =
        frame[..super::HEADER_SIZE]
            .try_into()
            .map_err(|_| WireError::FrameLengthMismatch {
                expected: super::HEADER_SIZE,
                actual: frame.len(),
            })?;
    let payload_length = payload_len_from_header(header)?;
    let expected_length = super::HEADER_SIZE + payload_length;
    if frame.len() != expected_length {
        return Err(WireError::FrameLengthMismatch {
            expected: expected_length,
            actual: frame.len(),
        });
    }
    Ok((
        get_u16(header, 6),
        get_u64(header, 16),
        get_u64(header, 24),
        &frame[super::HEADER_SIZE..],
    ))
}

fn decode_message(
    kind: u16,
    generation: u64,
    sequence: u64,
    payload: &[u8],
) -> Result<Message, WireError> {
    let message = match kind {
        KIND_ERROR => Message::Error {
            reason: get_u32(payload, 0),
            native_error: get_u32(payload, 4),
        },
        KIND_PING => Message::Ping {
            challenge: sequence,
        },
        KIND_PONG => Message::Pong {
            challenge: sequence,
        },
        KIND_GRANT => Message::Grant { generation },
        KIND_REVOKE => Message::Revoke { generation },
        KIND_RESET => Message::Reset { generation },
        KIND_CLOSE => Message::Close,
        _ => decode_event(kind, generation, sequence, payload)?,
    };
    if canonical_message_header(&message)? != (kind, generation, sequence) {
        return Err(WireError::InvalidField {
            field: "runtime header",
        });
    }
    Ok(message)
}

fn decode_event(
    kind: u16,
    generation: u64,
    sequence: u64,
    payload: &[u8],
) -> Result<Message, WireError> {
    let connection_id = get_u64(payload, 0);
    if kind == KIND_RETIRE {
        return Ok(Message::Retire {
            generation,
            sequence,
            connection_id,
        });
    }
    if kind == KIND_POINTER_LOST {
        return Ok(Message::PointerLost {
            generation,
            sequence,
            connection_id,
        });
    }

    let captured_qpc = get_u64(payload, 8);
    Ok(match kind {
        KIND_BASELINE => Message::Baseline {
            generation,
            sequence,
            connection_id,
            captured_qpc,
        },
        KIND_POINTER_READY => Message::PointerReady {
            generation,
            sequence,
            connection_id,
            captured_qpc,
        },
        KIND_OBSERVATION => {
            let (held, gesture) = decode_observation_effects(payload)?;
            Message::Observation(Observation {
                generation,
                sequence,
                connection_id,
                captured_qpc,
                held,
                gesture,
                wheel_edges: get_u64(payload, 24),
            })
        }
        KIND_MOVE => Message::Move {
            generation,
            sequence,
            connection_id,
            captured_qpc,
            dx: get_i32(payload, 16),
            dy: get_i32(payload, 20),
            tap_token: get_u64(payload, 24),
        },
        KIND_SCROLL => Message::Scroll {
            generation,
            sequence,
            connection_id,
            captured_qpc,
            steps: get_i16(payload, 16),
            axis: match payload[18] {
                1 => WheelAxis::Vertical,
                2 => WheelAxis::Horizontal,
                _ => {
                    return Err(WireError::InvalidField {
                        field: "scroll axis",
                    });
                }
            },
        },
        KIND_DRAG => Message::Drag {
            generation,
            sequence,
            connection_id,
            captured_qpc,
            tap_token: get_u64(payload, 16),
            phase: match payload[24] {
                1 => DragPhase::Begin,
                2 => DragPhase::End,
                3 => DragPhase::Cancel,
                _ => {
                    return Err(WireError::InvalidField {
                        field: "drag phase",
                    });
                }
            },
        },
        _ => return Err(WireError::UnknownKind { kind }),
    })
}

fn decode_observation_effects(payload: &[u8]) -> Result<(HeldUpdate, Option<Gesture>), WireError> {
    let held_mask = get_u64(payload, 16);
    let held = match payload[40] {
        0 if held_mask == 0 => HeldUpdate::Unchanged,
        1 => HeldUpdate::Replace(held_mask),
        2 if held_mask == 0 => HeldUpdate::DropTouch,
        _ => {
            return Err(WireError::InvalidField {
                field: "observation held state",
            });
        }
    };
    let tap_token = get_u64(payload, 32);
    let gesture = match payload[41] {
        0 if tap_token == 0 => None,
        kind_id => {
            let kind = BindingKind::from_id(kind_id)
                .filter(|kind| kind.is_gesture())
                .ok_or(WireError::InvalidField {
                    field: "observation gesture kind",
                })?;
            Some(Gesture { kind, tap_token })
        }
    };
    Ok((held, gesture))
}

fn decode_action(kind: u16, value: u16) -> Result<Action, WireError> {
    match kind {
        1 => Ok(Action::Held(Target::Key(
            KeyCode::new(value).map_err(|_| WireError::InvalidKeyCode { id: value })?,
        ))),
        2 => Ok(Action::Held(Target::Mouse(
            MouseButton::from_id(value).ok_or(WireError::InvalidMouseButton { id: value })?,
        ))),
        3 => Ok(Action::Wheel(
            WheelDirection::from_id(value).ok_or(WireError::InvalidWheelDirection { id: value })?,
        )),
        kind => Err(WireError::InvalidActionKind { kind }),
    }
}
