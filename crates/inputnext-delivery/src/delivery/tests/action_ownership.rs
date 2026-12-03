use super::super::{ApplyOutcome, DeliveryError, DeliveryReducer, Direction, PendingAction};
use super::{config, held, key, observe, start};
use crate::targets::{Action, WheelDirection};
use crate::wire::{BindingKind, Gesture, HeldUpdate, Message, Observation};

#[test]
fn ordered_actions_share_targets_and_release_after_last_owner() {
    let shared = key(0x1e);
    let later = key(0x20);
    let first = [Action::Held(shared), Action::Held(later)];
    let second = [Action::Held(shared)];
    let mut reducer = DeliveryReducer::new(config(
        &[(&first, false), (&second, false)],
        &[],
        false,
        false,
    ));
    start(&mut reducer, 1);
    observe(&mut reducer, 1, 2, HeldUpdate::Replace(3), 0, None).unwrap();
    let down = held(reducer.next_action().unwrap().unwrap());
    assert_eq!(down.operation.target, shared);
    reducer.complete_action(down.id, true).unwrap();
    let down = held(reducer.next_action().unwrap().unwrap());
    assert_eq!(down.operation.target, later);
    reducer.complete_action(down.id, true).unwrap();
    assert_eq!(reducer.next_action().unwrap(), None);
    observe(&mut reducer, 1, 3, HeldUpdate::Replace(2), 0, None).unwrap();
    let up = held(reducer.next_action().unwrap().unwrap());
    assert_eq!(
        (up.operation.target, up.operation.direction),
        (later, Direction::Up)
    );
    reducer.complete_action(up.id, true).unwrap();
    observe(&mut reducer, 1, 4, HeldUpdate::Replace(0), 0, None).unwrap();
    let up = held(reducer.next_action().unwrap().unwrap());
    assert_eq!(
        (up.operation.target, up.operation.direction),
        (shared, Direction::Up)
    );
    reducer.complete_action(up.id, false).unwrap();
    assert_eq!(reducer.next_release_target(), Some(shared));
    let retry = held(reducer.next_action().unwrap().unwrap());
    reducer.complete_action(retry.id, true).unwrap();
    assert_eq!(reducer.next_action().unwrap(), None);
}

#[test]
fn touch_loss_clears_only_its_owners_across_connections() {
    let shared = key(0x1e);
    let exclusive_touch = key(0x20);
    let independent = key(0x21);
    let touch = [Action::Held(shared), Action::Held(exclusive_touch)];
    let ordinary = [Action::Held(independent)];
    let other_connection = [Action::Held(shared)];
    let mut reducer = DeliveryReducer::new(config(
        &[
            (&touch, true),
            (&ordinary, false),
            (&other_connection, false),
        ],
        &[],
        false,
        false,
    ));
    start(&mut reducer, 1);
    reducer
        .apply(&Message::Baseline {
            generation: 1,
            sequence: 2,
            connection_id: 22,
            captured_qpc: 101,
        })
        .unwrap();
    observe(&mut reducer, 1, 3, HeldUpdate::Replace(0b011), 0, None).unwrap();
    for expected in [shared, exclusive_touch, independent] {
        let pending = held(reducer.next_action().unwrap().unwrap());
        assert_eq!(
            (pending.operation.target, pending.operation.direction),
            (expected, Direction::Down)
        );
        reducer.complete_action(pending.id, true).unwrap();
    }
    assert_eq!(reducer.next_action().unwrap(), None);
    reducer
        .apply(&Message::Observation(Observation {
            generation: 1,
            sequence: 4,
            connection_id: 22,
            captured_qpc: 102,
            held: HeldUpdate::Replace(0b100),
            wheel_edges: 0,
            gesture: None,
        }))
        .unwrap();
    assert_eq!(reducer.next_action().unwrap(), None);

    observe(&mut reducer, 1, 5, HeldUpdate::DropTouch, 0, None).unwrap();
    let pending = held(reducer.next_action().unwrap().unwrap());
    assert_eq!(
        (pending.operation.target, pending.operation.direction),
        (exclusive_touch, Direction::Up)
    );
    reducer.complete_action(pending.id, true).unwrap();
    assert_eq!(reducer.next_action().unwrap(), None);

    reducer
        .apply(&Message::Retire {
            generation: 1,
            sequence: 6,
            connection_id: 22,
        })
        .unwrap();
    let pending = held(reducer.next_action().unwrap().unwrap());
    assert_eq!(
        (pending.operation.target, pending.operation.direction),
        (shared, Direction::Up)
    );
    reducer.complete_action(pending.id, true).unwrap();
    assert_eq!(reducer.next_action().unwrap(), None);

    observe(&mut reducer, 1, 7, HeldUpdate::Replace(0), 0, None).unwrap();
    let pending = held(reducer.next_action().unwrap().unwrap());
    assert_eq!(
        (pending.operation.target, pending.operation.direction),
        (independent, Direction::Up)
    );
    reducer.complete_action(pending.id, true).unwrap();
    assert_eq!(reducer.next_action().unwrap(), None);
}

#[test]
fn later_cyclic_rule_keeps_earlier_precedence() {
    let a = key(0x20);
    let b = key(0x1e);
    let first = [Action::Held(a), Action::Held(b)];
    let second = [Action::Held(b), Action::Held(a)];
    let mut reducer = DeliveryReducer::new(config(
        &[(&first, false), (&second, false)],
        &[],
        false,
        false,
    ));
    start(&mut reducer, 1);
    observe(&mut reducer, 1, 2, HeldUpdate::Replace(3), 0, None).unwrap();
    let one = held(reducer.next_action().unwrap().unwrap());
    assert_eq!(one.operation.target, a);
    reducer.complete_action(one.id, true).unwrap();
    let two = held(reducer.next_action().unwrap().unwrap());
    assert_eq!(two.operation.target, b);
    reducer.complete_action(two.id, true).unwrap();
    assert_eq!(reducer.next_action().unwrap(), None);
}

#[test]
fn wheel_occurrences_keep_order_and_are_consumed_once() {
    let rule = [
        Action::Wheel(WheelDirection::Down),
        Action::Wheel(WheelDirection::Up),
        Action::Held(key(0x1e)),
    ];
    let mut reducer = DeliveryReducer::new(config(&[(&rule, false)], &[], false, false));
    start(&mut reducer, 1);
    observe(&mut reducer, 1, 2, HeldUpdate::Replace(1), 0, None).unwrap();
    let PendingAction::Wheel(first) = reducer.next_action().unwrap().unwrap() else {
        panic!("wheel first")
    };
    assert_eq!(first.direction, WheelDirection::Down);
    reducer.complete_action(first.id, false).unwrap();
    let PendingAction::Wheel(second) = reducer.next_action().unwrap().unwrap() else {
        panic!("wheel second")
    };
    assert_eq!(second.direction, WheelDirection::Up);
    reducer.complete_action(second.id, true).unwrap();
    let down = held(reducer.next_action().unwrap().unwrap());
    reducer.complete_action(down.id, true).unwrap();
    assert_eq!(reducer.next_action().unwrap(), None);
    assert_eq!(
        observe(&mut reducer, 1, 3, HeldUpdate::Unchanged, 0, None),
        Err(DeliveryError::InvalidMessage)
    );
}

#[test]
fn discarded_stale_effect_reserves_sequence_and_stale_frames_are_read_only() {
    let mut reducer = DeliveryReducer::new(config(&[], &[], false, false));
    start(&mut reducer, 5);
    assert!(reducer.is_current_frame(5, 2));
    let stale = Observation {
        generation: 5,
        sequence: 2,
        connection_id: 11,
        captured_qpc: 110,
        held: HeldUpdate::Unchanged,
        wheel_edges: 0,
        gesture: None,
    };
    assert_eq!(
        reducer.discard_observation(&stale),
        Ok(ApplyOutcome::Applied)
    );
    assert_eq!(
        reducer.discard_observation(&stale),
        Ok(ApplyOutcome::IgnoredStaleSequence)
    );
    assert!(!reducer.is_current_frame(5, 2));
    assert!(!reducer.is_current_frame(4, 3));
}

#[test]
fn contact_cancel_preserves_shared_persistent_owner() {
    let shared = key(0x1e);
    let physical = [Action::Held(shared)];
    let gesture = [
        Action::Held(shared),
        Action::Held(key(0x20)),
        Action::Held(key(0x21)),
    ];
    let mut reducer = DeliveryReducer::new(config(
        &[(&physical, false)],
        &[(BindingKind::SwipeLeft, &gesture)],
        true,
        false,
    ));
    start(&mut reducer, 1);
    reducer
        .apply(&Message::PointerReady {
            generation: 1,
            sequence: 2,
            connection_id: 11,
            captured_qpc: 101,
        })
        .unwrap();
    observe(&mut reducer, 1, 3, HeldUpdate::Replace(1), 0, None).unwrap();
    let down = held(reducer.next_action().unwrap().unwrap());
    reducer.complete_action(down.id, true).unwrap();
    observe(
        &mut reducer,
        1,
        4,
        HeldUpdate::Unchanged,
        0,
        Some(Gesture {
            kind: BindingKind::SwipeLeft,
            tap_token: 0,
        }),
    )
    .unwrap();
    let contact_down = held(reducer.next_action().unwrap().unwrap());
    assert_eq!(contact_down.operation.target, key(0x20));
    reducer.complete_action(contact_down.id, true).unwrap();
    reducer.cancel_contact(11);
    let contact_up = held(reducer.next_action().unwrap().unwrap());
    assert_eq!(
        (contact_up.operation.target, contact_up.operation.direction),
        (key(0x20), Direction::Up)
    );
    reducer.complete_action(contact_up.id, true).unwrap();
    assert_eq!(reducer.next_action().unwrap(), None);
    observe(&mut reducer, 1, 5, HeldUpdate::Replace(0), 0, None).unwrap();
    let up = held(reducer.next_action().unwrap().unwrap());
    assert_eq!(up.operation.target, shared);
    reducer.complete_action(up.id, true).unwrap();
}
