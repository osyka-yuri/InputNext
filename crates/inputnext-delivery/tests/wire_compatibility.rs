#![allow(
    clippy::expect_used,
    reason = "A malformed shared fixture must stop the test at the failing record."
)]

use inputnext_delivery::wire::{
    REASON_ABANDONED_MUTEX, REASON_BOOTSTRAP, REASON_BUSY, REASON_DELIVERY, REASON_PROTOCOL,
};
use inputnext_delivery::{
    Action, ApplyOutcome, Binding, BindingKind, DeliveryReducer, Direction, Handshake,
    HandshakeKind, KeyCode, MAX_FRAME_SIZE, Message, OperationSource, PendingAction,
    SessionConfiguration, Target, WireError, decode_frame, decode_handshake, encode_frame,
    encode_handshake, keys::is_catalogued,
};
use std::vec::Vec;

const WIRE_VECTORS: &str = include_str!("../../../tests/support/system_input/wire_vectors.inc");
const SCAN_CODES: &str = include_str!("../../../tests/support/keyboard/scan_codes.inc");

fn vectors() -> impl Iterator<Item = (&'static str, bool, Vec<u8>)> {
    WIRE_VECTORS.lines().map(|line| {
        let record = line
            .strip_prefix('"')
            .and_then(|line| line.strip_suffix("\\n\""))
            .expect("fixture string literal");
        let mut fields = record.split_ascii_whitespace();
        let name = fields.next().expect("fixture name");
        let acceptance = fields.next().expect("fixture acceptance sign");
        let hex = fields.next().expect("fixture bytes");
        assert_eq!(fields.next(), None, "{name}");
        assert_eq!(hex.len() % 2, 0, "{name}");
        let bytes = (0..hex.len())
            .step_by(2)
            .map(|index| u8::from_str_radix(&hex[index..index + 2], 16).expect("fixture hex byte"))
            .collect();
        (name, acceptance == "+", bytes)
    })
}

fn is_handshake(frame: &[u8]) -> bool {
    matches!(u16::from_le_bytes([frame[6], frame[7]]), 1 | 2)
}

fn mutation_round_trips_when_accepted(frame: &[u8], handshake: bool, context: &str) -> bool {
    let mut output = [0; MAX_FRAME_SIZE];
    if handshake {
        let Ok(decoded) = decode_handshake(frame) else {
            return false;
        };
        let size = encode_handshake(&decoded, &mut output).expect("encode accepted mutation");
        assert_eq!(&output[..size], frame, "{context}");
    } else {
        let Ok(decoded) = decode_frame(frame) else {
            return false;
        };
        let size = encode_frame(&decoded, &mut output).expect("encode accepted mutation");
        assert_eq!(&output[..size], frame, "{context}");
    }
    true
}

#[test]
fn wire_matches_shared_cpp_vectors() {
    let mut valid = 0;
    let mut invalid = 0;
    let mut output = [0; MAX_FRAME_SIZE];
    for (name, accepted, bytes) in vectors() {
        if accepted {
            valid += 1;
            if is_handshake(&bytes) {
                let handshake = decode_handshake(&bytes)
                    .unwrap_or_else(|error| panic!("valid handshake {name}: {error:?}"));
                let size = encode_handshake(&handshake, &mut output)
                    .unwrap_or_else(|error| panic!("encode handshake {name}: {error:?}"));
                assert_eq!(&output[..size], bytes, "{name}");
            } else {
                let message = decode_frame(&bytes)
                    .unwrap_or_else(|error| panic!("valid runtime frame {name}: {error:?}"));
                let size = encode_frame(&message, &mut output)
                    .unwrap_or_else(|error| panic!("encode runtime {name}: {error:?}"));
                assert_eq!(&output[..size], bytes, "{name}");
            }
        } else {
            invalid += 1;
            let result = if is_handshake(&bytes) {
                decode_handshake(&bytes).map(|_| ())
            } else {
                decode_frame(&bytes).map(|_| ())
            };
            assert!(result.is_err(), "malformed fixture accepted: {name}");
        }
    }
    assert_eq!(valid, 36);
    assert_eq!(invalid, 41);
}

#[test]
fn valid_wire_frames_reject_every_truncation_and_trailing_byte() {
    for (name, accepted, bytes) in vectors() {
        if !accepted {
            continue;
        }
        let handshake = is_handshake(&bytes);
        for length in 0..bytes.len() {
            let prefix = &bytes[..length];
            let result = if handshake {
                decode_handshake(prefix).map(|_| ())
            } else {
                decode_frame(prefix).map(|_| ())
            };
            assert!(result.is_err(), "{name}: accepted {length}-byte prefix");
        }

        let mut trailing = bytes;
        trailing.push(0);
        let result = if handshake {
            decode_handshake(&trailing).map(|_| ())
        } else {
            decode_frame(&trailing).map(|_| ())
        };
        assert!(result.is_err(), "{name}: accepted a trailing byte");
    }
}

#[test]
fn single_bit_wire_mutations_are_rejected_or_remain_canonical() {
    const MUTATION_FIXTURES: [&str; 3] = [
        "hello_indexed_gesture_slot_1",
        "observation_mixed",
        "observation_indexed_gesture_slot_1",
    ];
    let mut accepted_mutations = 0_usize;
    let mut rejected_mutations = 0_usize;
    let mut selected_fixtures = 0_usize;
    for (name, accepted, bytes) in vectors() {
        if !MUTATION_FIXTURES.contains(&name) {
            continue;
        }
        assert!(accepted, "mutation control must decode: {name}");
        selected_fixtures += 1;
        let handshake = is_handshake(&bytes);
        for offset in 0..bytes.len() {
            for bit in 0..u8::BITS {
                let mut mutation = bytes.clone();
                mutation[offset] ^= 1_u8 << bit;
                let context = format!("{name}: byte {offset}, bit {bit}");
                if mutation_round_trips_when_accepted(&mutation, handshake, &context) {
                    accepted_mutations += 1;
                } else {
                    rejected_mutations += 1;
                }
            }
        }
    }
    assert_eq!(selected_fixtures, MUTATION_FIXTURES.len());
    assert!(
        accepted_mutations > 0,
        "valid mutations exercise the encoder"
    );
    assert!(
        rejected_mutations > 0,
        "invalid mutations exercise validation"
    );
}

#[test]
fn indexed_gesture_slot_mutations_obey_the_binding_catalogue_index() {
    let mut frame = vectors()
        .into_iter()
        .find(|(name, accepted, _)| *name == "hello_indexed_gesture_slot_1" && *accepted)
        .expect("indexed gesture slot fixture")
        .2;
    assert!(
        decode_handshake(&frame).is_ok(),
        "fixture is a valid control"
    );

    let matching_kind = frame
        .iter()
        .enumerate()
        .filter_map(|(index, byte)| (*byte == 0x81).then_some(index))
        .collect::<Vec<_>>();
    assert_eq!(matching_kind.len(), 1, "fixture has one slot-1 identifier");
    let kind_offset = matching_kind[0];
    for invalid_kind in [0x80, 0x82, 0xbf, 0xc0] {
        frame[kind_offset] = invalid_kind;
        assert!(
            decode_handshake(&frame).is_err(),
            "binding index 1 must reject kind {invalid_kind:#04x}"
        );
    }
}

#[test]
fn indexed_gesture_wire_frame_pulses_its_exact_reducer_binding() {
    let fixture = |expected_name| {
        vectors()
            .into_iter()
            .find(|(name, accepted, _)| *name == expected_name && *accepted)
            .expect("indexed gesture fixture")
            .2
    };
    let hello = decode_handshake(&fixture("hello_indexed_gesture_slot_1"))
        .expect("valid indexed gesture handshake");
    let Message::Observation(observation) =
        decode_frame(&fixture("observation_indexed_gesture_slot_1"))
            .expect("valid indexed gesture observation")
    else {
        panic!("indexed gesture fixture is an observation");
    };
    let generation = observation.generation;
    let connection_id = observation.connection_id;
    let Action::Held(target) = hello.configuration.actions(1)[0] else {
        panic!("indexed gesture binds a held target");
    };
    let mut reducer = DeliveryReducer::new(hello.configuration);
    assert_eq!(
        reducer.apply(&Message::Grant { generation }),
        Ok(ApplyOutcome::Applied)
    );
    assert_eq!(
        reducer.apply(&Message::Baseline {
            generation,
            sequence: 1,
            connection_id,
            captured_qpc: 1,
        }),
        Ok(ApplyOutcome::Applied)
    );
    assert_eq!(
        reducer.apply(&Message::PointerReady {
            generation,
            sequence: 2,
            connection_id,
            captured_qpc: 1,
        }),
        Ok(ApplyOutcome::Applied)
    );
    assert_eq!(
        reducer.apply(&Message::Observation(observation)),
        Ok(ApplyOutcome::Applied)
    );

    let Some(PendingAction::Held(down)) = reducer.next_action().expect("reducer state") else {
        panic!("indexed gesture emits its configured down");
    };
    assert_eq!(down.operation.target, target);
    assert_eq!(down.operation.direction, Direction::Down);
    assert!(matches!(down.source, OperationSource::Contact { .. }));
    reducer
        .complete_action(down.id, true)
        .expect("complete pulse down");

    let Some(PendingAction::Held(up)) = reducer.next_action().expect("reducer state") else {
        panic!("indexed gesture emits its configured release");
    };
    assert_eq!(up.operation.target, target);
    assert_eq!(up.operation.direction, Direction::Up);
    reducer
        .complete_action(up.id, true)
        .expect("complete pulse release");
    assert_eq!(reducer.next_action().expect("settled reducer"), None);
}

#[test]
fn error_encoder_accepts_only_defined_reasons() {
    let mut output = [0; MAX_FRAME_SIZE];
    for reason in [
        REASON_BOOTSTRAP,
        REASON_BUSY,
        REASON_ABANDONED_MUTEX,
        REASON_PROTOCOL,
        REASON_DELIVERY,
    ] {
        assert!(
            encode_frame(
                &Message::Error {
                    reason,
                    native_error: 0,
                },
                &mut output,
            )
            .is_ok()
        );
    }
    for reason in [0, 6, u32::MAX] {
        assert_eq!(
            encode_frame(
                &Message::Error {
                    reason,
                    native_error: 0,
                },
                &mut output,
            ),
            Err(WireError::InvalidField { field: "reason" }),
        );
    }
}

#[test]
fn scan_codes_match_shared_cpp_catalogue() {
    let accepted: Vec<_> = SCAN_CODES
        .split(',')
        .map(str::trim)
        .filter(|token| !token.is_empty())
        .map(|token| {
            u16::from_str_radix(
                token
                    .strip_prefix("0x")
                    .expect("fixture scan code hex prefix"),
                16,
            )
            .expect("fixture scan code")
        })
        .collect();
    assert_eq!(accepted.len(), 99);
    assert!(accepted.is_sorted());

    let bindings = [Binding {
        kind: BindingKind::Physical,
        touch_dependent: false,
        first: 0,
        count: 1,
    }];
    let actions = [Action::Held(Target::Key(
        KeyCode::new(1).expect("catalogued key"),
    ))];
    let configuration =
        SessionConfiguration::new(&bindings, &actions, false, false, false).expect("catalogue");
    let handshake = Handshake {
        kind: HandshakeKind::Hello,
        nonce: [0; 16],
        configuration,
    };
    let mut frame = [0; MAX_FRAME_SIZE];
    let size = encode_handshake(&handshake, &mut frame).expect("encode handshake");

    for id in u16::MIN..=u16::MAX {
        let expected = accepted.binary_search(&id).is_ok();
        assert_eq!(is_catalogued(id), expected, "{id:#06x}");
        frame[90..92].copy_from_slice(&id.to_le_bytes());
        match decode_handshake(&frame[..size]) {
            Ok(decoded) => {
                assert!(expected, "{id:#06x}");
                assert_eq!(
                    decoded.configuration.actions(0),
                    [Action::Held(Target::Key(
                        KeyCode::new(id).expect("catalogued key")
                    ))]
                );
            }
            Err(error) => assert!(!expected, "{id:#06x}: {error:?}"),
        }
    }
}
