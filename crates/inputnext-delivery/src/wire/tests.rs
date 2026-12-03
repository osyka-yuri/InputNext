//! Cross-language golden vectors and catalogue boundary checks.

#![allow(
    clippy::expect_used,
    reason = "Fixture parsing should stop immediately when repository-owned golden data is malformed."
)]

use super::{
    BindingKind, HandshakeKind, HeldUpdate, Message, Observation, SessionConfiguration, WireError,
    decode_frame, decode_handshake, payload_len_from_header,
};
use crate::{Action, Binding, Gesture, KeyCode, MAX_ACTIONS, MAX_BINDINGS, Target, WheelDirection};
use std::vec::Vec;

const VECTORS: &str = include_str!("../../../../tests/support/system_input/wire_vectors.inc");

fn vectors() -> Vec<(&'static str, bool, Vec<u8>)> {
    VECTORS
        .lines()
        .map(|line| {
            let record = line
                .trim()
                .strip_prefix('"')
                .expect("quoted shared fixture")
                .strip_suffix("\\n\"")
                .expect("fixture line terminator");
            let (name, remainder) = record.split_once(' ').expect("fixture name");
            let (sign, hex) = remainder
                .trim_start()
                .split_once(' ')
                .expect("fixture status");
            let (pairs, remainder) = hex.as_bytes().as_chunks::<2>();
            assert!(remainder.is_empty(), "each fixture byte has two hex digits");
            let bytes = pairs
                .iter()
                .map(|pair| {
                    u8::from_str_radix(core::str::from_utf8(pair).expect("ASCII hex"), 16)
                        .expect("valid hex byte")
                })
                .collect();
            (name, sign == "+", bytes)
        })
        .collect()
}

#[test]
fn mixed_handshake_decodes_the_expected_catalogue_and_options() {
    let fixture = vectors()
        .into_iter()
        .find(|(name, _, _)| *name == "hello_mixed")
        .expect("hello_mixed fixture")
        .2;
    let handshake = decode_handshake(&fixture).expect("decode mixed handshake");
    assert_eq!(handshake.kind, HandshakeKind::Hello);
    assert_eq!(
        handshake.nonce,
        [
            0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd,
            0xee, 0xff
        ]
    );

    let configuration = &handshake.configuration;
    assert_eq!(configuration.bindings().len(), 3);
    assert_eq!(configuration.bindings()[0].kind, BindingKind::Physical);
    assert_eq!(configuration.bindings()[0].first, 0);
    assert_eq!(configuration.bindings()[0].count, 3);
    assert!(!configuration.bindings()[0].touch_dependent);
    assert_eq!(configuration.bindings()[1].kind, BindingKind::Physical);
    assert!(configuration.bindings()[1].touch_dependent);
    assert_eq!(configuration.bindings()[2].kind, BindingKind::Tap);
    assert_eq!(configuration.gesture_binding(BindingKind::Tap), Some(2));
    assert_eq!(configuration.held_mask(), 0b001);
    assert_eq!(configuration.wheel_only_mask(), 0b010);
    assert_eq!(configuration.touch_mask(), 0b010);
    assert!(configuration.pointer_enabled());
    assert!(configuration.scroll_enabled());
    assert!(configuration.drag_enabled());
    assert!(configuration.contacts_enabled());

    assert!(matches!(
        configuration.actions(0),
        [Action::Held(Target::Key(key)), Action::Wheel(WheelDirection::Up), ..]
            if key.id() == 0x1d
    ));
    assert_eq!(
        configuration.actions(1),
        [Action::Wheel(WheelDirection::Right)]
    );
    assert!(matches!(
        configuration.actions(2),
        [
            Action::Held(Target::Mouse(button)),
            Action::Held(Target::Key(key))
        ] if button.id() == 1 && key.id() == 0x39
    ));
}

#[test]
fn full_catalogue_uses_independent_binding_and_action_limits() {
    let fixture = vectors()
        .into_iter()
        .find(|(name, _, _)| *name == "hello_full_catalogue")
        .expect("full catalogue fixture")
        .2;
    let handshake = decode_handshake(&fixture).expect("decode maximum catalogue");
    let configuration = &handshake.configuration;

    assert_eq!(configuration.bindings().len(), MAX_BINDINGS);
    assert_eq!(configuration.all_actions().len(), MAX_ACTIONS);
    assert_eq!(configuration.held_mask(), 1_u64 << 63);
    assert_eq!(configuration.wheel_only_mask(), (1_u64 << 63) - 1);
    assert_eq!(configuration.bindings()[63].first, 254);
    assert_eq!(configuration.bindings()[63].count, 1);
    assert_eq!(configuration.actions(63).len(), 1);
}

#[test]
fn mixed_observation_decodes_all_effects_independently() {
    let fixture = vectors()
        .into_iter()
        .find(|(name, _, _)| *name == "observation_mixed")
        .expect("observation_mixed fixture")
        .2;
    let Message::Observation(Observation {
        generation,
        sequence,
        connection_id,
        captured_qpc,
        held,
        wheel_edges,
        gesture,
    }) = decode_frame(&fixture).expect("decode mixed observation")
    else {
        panic!("fixture is an observation");
    };

    assert_eq!(generation, 0x0102_0304_0506_0708);
    assert_eq!(sequence, 0x1112_1314_1516_1718);
    assert_eq!(connection_id, 0x2122_2324_2526_2728);
    assert_eq!(captured_qpc, 0x3132_3334_3536_3738);
    assert_eq!(held, HeldUpdate::Replace(1));
    assert_eq!(wheel_edges, 2);
    assert_eq!(
        gesture,
        Some(Gesture {
            kind: BindingKind::Tap,
            tap_token: 0x11,
        })
    );
}

#[test]
fn header_preflight_bounds_variable_catalogues_and_rejects_bad_lengths() {
    let full = vectors()
        .into_iter()
        .find(|(name, _, _)| *name == "hello_full_catalogue")
        .expect("full catalogue fixture")
        .2;
    assert_eq!(
        payload_len_from_header(full[..64].try_into().expect("header")),
        Ok(1296)
    );

    let mut header: [u8; 64] = full[..64].try_into().expect("header");
    header[8..12].copy_from_slice(&20_u32.to_le_bytes());
    assert_eq!(
        payload_len_from_header(&header),
        Ok(20),
        "preflight leaves count equality to body decode"
    );

    for declared in [0, 19, 21, 1300, u32::MAX] {
        header[8..12].copy_from_slice(&declared.to_le_bytes());
        assert!(payload_len_from_header(&header).is_err());
    }

    assert_eq!(
        decode_frame(&full),
        Err(WireError::WrongFrameClass),
        "handshake data stays outside the operational message queue"
    );
}

#[test]
fn constructor_rejects_noncanonical_spans_duplicate_held_and_capacity_overflow() {
    let key = KeyCode::new(0x1d).expect("key");
    let binding = |kind, first, count| Binding {
        kind,
        touch_dependent: false,
        first,
        count,
    };

    assert!(
        SessionConfiguration::new(
            &[binding(BindingKind::Physical, 1, 1)],
            &[Action::Held(Target::Key(key))],
            false,
            false,
            false
        )
        .is_err()
    );
    assert!(
        SessionConfiguration::new(
            &[binding(BindingKind::Physical, 0, 2)],
            &[
                Action::Held(Target::Key(key)),
                Action::Held(Target::Key(key))
            ],
            false,
            false,
            false
        )
        .is_err()
    );

    let too_many_bindings = [binding(BindingKind::Physical, 0, 1); MAX_BINDINGS + 1];
    assert!(
        SessionConfiguration::new(
            &too_many_bindings,
            &[Action::Held(Target::Key(key))],
            false,
            false,
            false
        )
        .is_err()
    );

    let too_many_actions = [Action::Wheel(WheelDirection::Up); MAX_ACTIONS + 1];
    assert!(SessionConfiguration::new(&[], &too_many_actions, false, false, false).is_err());
}

#[test]
fn observation_catalogue_masks_and_neutral_drop_touch_timestamp_are_enforced() {
    let key = KeyCode::new(0x1d).expect("key");
    let bindings = [
        Binding {
            kind: BindingKind::Physical,
            touch_dependent: false,
            first: 0,
            count: 2,
        },
        Binding {
            kind: BindingKind::Physical,
            touch_dependent: true,
            first: 2,
            count: 1,
        },
        Binding {
            kind: BindingKind::SwipeLeft,
            touch_dependent: false,
            first: 3,
            count: 1,
        },
    ];
    let config = SessionConfiguration::new(
        &bindings,
        &[
            Action::Held(Target::Key(key)),
            Action::Wheel(WheelDirection::Up),
            Action::Wheel(WheelDirection::Down),
            Action::Wheel(WheelDirection::Down),
        ],
        false,
        false,
        false,
    )
    .expect("valid catalogue");

    let base = Observation {
        generation: 1,
        sequence: 1,
        connection_id: 1,
        captured_qpc: 1,
        held: HeldUpdate::Replace(0b001),
        wheel_edges: 0b010,
        gesture: None,
    };
    assert!(config.allows_observation(&base));
    assert!(!config.allows_observation(&Observation {
        held: HeldUpdate::Replace(0b1000),
        ..base
    }));
    assert!(!config.allows_observation(&Observation {
        wheel_edges: 0b001,
        ..base
    }));

    let bare_drop = Observation {
        captured_qpc: 0,
        held: HeldUpdate::DropTouch,
        wheel_edges: 0,
        gesture: None,
        ..base
    };
    assert!(config.allows_observation(&bare_drop));
    assert!(!config.allows_observation(&Observation {
        captured_qpc: 1,
        ..bare_drop
    }));
    assert!(config.allows_observation(&Observation {
        captured_qpc: 5,
        gesture: Some(Gesture {
            kind: BindingKind::SwipeLeft,
            tap_token: 0,
        }),
        ..bare_drop
    }));
    assert!(!config.allows_observation(&Observation {
        captured_qpc: 5,
        gesture: Some(Gesture {
            kind: BindingKind::Tap,
            tap_token: 2,
        }),
        ..bare_drop
    }));
    assert!(!config.allows_observation(&Observation {
        gesture: Some(Gesture {
            kind: BindingKind::Tap,
            tap_token: 0,
        }),
        ..bare_drop
    }));
}
