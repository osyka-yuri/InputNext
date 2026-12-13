//! Cross-language golden vectors and catalogue boundary checks.

#![allow(
    clippy::expect_used,
    reason = "Fixture parsing should stop immediately when repository-owned golden data is malformed."
)]

use super::{
    BindingKind, HandshakeKind, HeldUpdate, INDEXED_GESTURE_ID_BASE, INDEXED_GESTURE_ID_LAST,
    IndexedGestureIndex, Message, Observation, SessionConfiguration, WireError, decode_frame,
    decode_handshake, payload_len_from_header,
};
use crate::{
    Action, Binding, Gesture, KeyCode, MAX_ACTIONS, MAX_BINDINGS, MouseButton, Target,
    WheelDirection,
};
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
fn indexed_gesture_ids_preserve_legacy_codes_and_reserve_only_the_defined_range() {
    assert_eq!(
        [
            BindingKind::None.id(),
            BindingKind::Physical.id(),
            BindingKind::SwipeLeft.id(),
            BindingKind::SwipeRight.id(),
            BindingKind::SwipeUp.id(),
            BindingKind::SwipeDown.id(),
            BindingKind::Tap.id(),
            BindingKind::TwoFingerTap.id(),
        ],
        [0, 1, 2, 3, 4, 5, 6, 7]
    );
    for (slot, id) in (0x80..=0xbf).enumerate() {
        let kind = BindingKind::indexed_gesture(slot).expect("valid gesture slot");
        assert_eq!(kind.id(), id);
        assert_eq!(kind.indexed_gesture_index(), Some(slot));
        assert_eq!(BindingKind::from_id(id), Some(kind));
    }
    assert_eq!(BindingKind::indexed_gesture(64), None);
    assert_eq!(BindingKind::indexed_gesture(usize::MAX), None);
    assert_eq!(BindingKind::from_id(0xc0), None);
    assert_eq!(
        IndexedGestureIndex::new(0).map(IndexedGestureIndex::get),
        Some(0)
    );
    assert_eq!(
        IndexedGestureIndex::new(MAX_BINDINGS - 1).map(IndexedGestureIndex::get),
        Some(MAX_BINDINGS - 1)
    );
    assert_eq!(IndexedGestureIndex::new(MAX_BINDINGS), None);
    assert_eq!(INDEXED_GESTURE_ID_LAST, 0xbf);

    for id in u8::MIN..=u8::MAX {
        let expected = matches!(
            id,
            0..=7 | INDEXED_GESTURE_ID_BASE..=INDEXED_GESTURE_ID_LAST
        );
        assert_eq!(BindingKind::from_id(id).is_some(), expected, "{id:#04x}");
    }
}

#[test]
fn indexed_gestures_use_their_full_catalogue_slot_without_extra_authority() {
    let physical_key = KeyCode::new(0x1d).expect("physical key");
    let gesture_key = KeyCode::new(0x3f).expect("gesture key");
    let actions = [
        Action::Held(Target::Key(physical_key)),
        Action::Held(Target::Key(gesture_key)),
    ];
    let indexed = BindingKind::indexed_gesture(1).expect("second catalogue slot");
    let bindings = [
        Binding {
            kind: BindingKind::Physical,
            touch_dependent: false,
            first: 0,
            count: 1,
        },
        Binding {
            kind: indexed,
            touch_dependent: false,
            first: 1,
            count: 1,
        },
    ];
    let configuration = SessionConfiguration::new(&bindings, &actions, false, false, false)
        .expect("indexed gesture occupies its own slot");
    assert_eq!(configuration.gesture_binding(indexed), Some(1));

    let observation = Observation {
        generation: 1,
        sequence: 1,
        connection_id: 1,
        captured_qpc: 1,
        held: HeldUpdate::Unchanged,
        wheel_edges: 0,
        gesture: Some(Gesture {
            kind: indexed,
            tap_token: 0,
        }),
    };
    assert!(configuration.allows_observation(&observation));
    assert!(!configuration.allows_observation(&Observation {
        gesture: Some(Gesture {
            kind: indexed,
            tap_token: 1,
        }),
        ..observation
    }));
    assert!(!configuration.allows_observation(&Observation {
        gesture: Some(Gesture {
            kind: BindingKind::indexed_gesture(0).expect("first catalogue slot"),
            tap_token: 0,
        }),
        ..observation
    }));

    let wrong_slot = [
        bindings[0],
        Binding {
            kind: BindingKind::indexed_gesture(0).expect("first catalogue slot"),
            ..bindings[1]
        },
    ];
    assert!(SessionConfiguration::new(&wrong_slot, &actions, false, false, false).is_err());
    let touch_dependent = [
        bindings[0],
        Binding {
            touch_dependent: true,
            ..bindings[1]
        },
    ];
    assert!(SessionConfiguration::new(&touch_dependent, &actions, false, false, false).is_err());

    let indexed_lmb = [Binding {
        kind: BindingKind::indexed_gesture(0).expect("first catalogue slot"),
        touch_dependent: false,
        first: 0,
        count: 1,
    }];
    let lmb_action = [Action::Held(Target::Mouse(
        MouseButton::from_id(1).expect("left mouse button"),
    ))];
    assert!(SessionConfiguration::new(&indexed_lmb, &lmb_action, true, false, true).is_err());

    let unconfigured =
        SessionConfiguration::new(&bindings[..1], &actions[..1], false, false, false)
            .expect("physical-only catalogue");
    assert!(!unconfigured.allows_observation(&observation));
}

#[test]
fn indexed_gesture_range_matches_the_entire_binding_catalogue() {
    let mut bindings = [Binding {
        kind: BindingKind::Physical,
        touch_dependent: false,
        first: 0,
        count: 1,
    }; MAX_BINDINGS];
    let actions = [Action::Wheel(WheelDirection::Up); MAX_BINDINGS];
    for (index, binding) in bindings.iter_mut().enumerate() {
        binding.first = u8::try_from(index).expect("slot fits the action offset");
    }
    let last_slot = MAX_BINDINGS - 1;
    let last_gesture = BindingKind::indexed_gesture(last_slot).expect("last binding slot");
    bindings[last_slot].kind = last_gesture;

    let configuration = SessionConfiguration::new(&bindings, &actions, false, false, false)
        .expect("full catalogue");
    assert_eq!(last_gesture.id(), INDEXED_GESTURE_ID_LAST);
    assert_eq!(
        configuration.gesture_binding(last_gesture),
        Some(u8::try_from(last_slot).expect("binding ID fits"))
    );

    bindings[last_slot].kind =
        BindingKind::indexed_gesture(last_slot - 1).expect("preceding binding slot");
    assert!(SessionConfiguration::new(&bindings, &actions, false, false, false).is_err());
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
