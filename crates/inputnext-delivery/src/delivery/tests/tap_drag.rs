use super::super::{
    ApplyOutcome, DeliveryError, DeliveryReducer, Direction, OperationSource, PendingAction,
    SkipReason,
};
use super::{config, config_with_options, held, lmb, observe, start};
use crate::targets::{Action, DragPhase, WheelAxis, WheelDirection};
use crate::wire::{BindingKind, Gesture, HeldUpdate, Message};

fn ready_pointer(reducer: &mut DeliveryReducer, sequence: u64) {
    reducer
        .apply(&Message::PointerReady {
            generation: 1,
            sequence,
            connection_id: 11,
            captured_qpc: 100 + sequence,
        })
        .unwrap();
}

fn complete_tap(reducer: &mut DeliveryReducer, sequence: u64, tap_token: u64) {
    observe(
        reducer,
        1,
        sequence,
        HeldUpdate::Unchanged,
        0,
        Some(Gesture {
            kind: BindingKind::Tap,
            tap_token,
        }),
    )
    .unwrap();
    let down = held(reducer.next_action().unwrap().unwrap());
    assert!(down.permits_drag);
    assert_eq!(down.tap_token, tap_token);
    reducer.complete_action(down.id, true).unwrap();
    let up = held(reducer.next_action().unwrap().unwrap());
    assert_eq!(up.operation.direction, Direction::Up);
    assert_eq!(up.tap_token, tap_token);
    reducer.complete_action(up.id, true).unwrap();
}

#[test]
fn contact_tap_owns_its_exact_lmb_pair_and_drag() {
    let tap = [Action::Held(lmb())];
    let wheel = [Action::Wheel(WheelDirection::Up)];
    let mut reducer = DeliveryReducer::new(config(
        &[(&wheel, false)],
        &[(BindingKind::Tap, &tap)],
        true,
        true,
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
    observe(
        &mut reducer,
        1,
        3,
        HeldUpdate::Unchanged,
        0,
        Some(Gesture {
            kind: BindingKind::Tap,
            tap_token: 44,
        }),
    )
    .unwrap();
    let down = held(reducer.next_action().unwrap().unwrap());
    assert!(down.permits_drag);
    assert_eq!(down.tap_token, 44);
    assert_eq!(
        down.source,
        OperationSource::Contact {
            generation: 1,
            connection_id: 11,
            captured_qpc: 104
        }
    );
    reducer.complete_action(down.id, true).unwrap();
    let up = held(reducer.next_action().unwrap().unwrap());
    assert_eq!((up.operation.direction, up.tap_token), (Direction::Up, 44));
    reducer.complete_action(up.id, true).unwrap();
    assert!(reducer.finish_completed_tap(|generation| generation == 1));

    observe(&mut reducer, 1, 4, HeldUpdate::Unchanged, 1, None).unwrap();
    let PendingAction::Wheel(wheel) = reducer.next_action().unwrap().unwrap() else {
        panic!("expected a pending wheel action");
    };
    let begin_drag = Message::Drag {
        generation: 1,
        sequence: 5,
        connection_id: 11,
        captured_qpc: 105,
        tap_token: 44,
        phase: DragPhase::Begin,
    };
    assert_eq!(
        reducer.apply(&begin_drag),
        Err(DeliveryError::PlanStillActive)
    );
    reducer.complete_action(wheel.id, false).unwrap();
    let ApplyOutcome::DragDown {
        operation,
        tap_token,
        ..
    } = reducer.apply(&begin_drag).unwrap()
    else {
        panic!("drag admitted")
    };
    assert_eq!(tap_token, 44);
    reducer.complete_operation(operation.id, true).unwrap();
    assert!(reducer.install_drag_owner(44));
    reducer
        .apply(&Message::Drag {
            generation: 1,
            sequence: 6,
            connection_id: 11,
            captured_qpc: 0,
            tap_token: 44,
            phase: DragPhase::End,
        })
        .unwrap();
    let up = held(reducer.next_action().unwrap().unwrap());
    assert_eq!(up.operation.target, lmb());
    reducer.complete_action(up.id, true).unwrap();
}

#[test]
fn failed_tap_release_cannot_arm_drag_until_release_retry_succeeds() {
    let tap = [Action::Held(lmb())];
    let mut reducer = DeliveryReducer::new(config(&[], &[(BindingKind::Tap, &tap)], true, true));
    start(&mut reducer, 1);
    ready_pointer(&mut reducer, 2);
    observe(
        &mut reducer,
        1,
        3,
        HeldUpdate::Unchanged,
        0,
        Some(Gesture {
            kind: BindingKind::Tap,
            tap_token: 44,
        }),
    )
    .unwrap();

    let down = held(reducer.next_action().unwrap().unwrap());
    reducer.complete_action(down.id, true).unwrap();
    let failed_up = held(reducer.next_action().unwrap().unwrap());
    assert_eq!(failed_up.operation.direction, Direction::Up);
    reducer.complete_action(failed_up.id, false).unwrap();
    assert!(!reducer.finish_completed_tap(|_| true));

    let retry = held(reducer.next_action().unwrap().unwrap());
    assert_eq!(
        (retry.operation.target, retry.operation.direction),
        (failed_up.operation.target, Direction::Up)
    );
    assert_ne!(retry.id, failed_up.id);
    assert!(!reducer.finish_completed_tap(|_| true));
    reducer.complete_action(retry.id, true).unwrap();
    assert!(reducer.finish_completed_tap(|generation| generation == 1));

    assert!(matches!(
        reducer.apply(&Message::Drag {
            generation: 1,
            sequence: 4,
            connection_id: 11,
            captured_qpc: 120,
            tap_token: 44,
            phase: DragPhase::Begin,
        }),
        Ok(ApplyOutcome::DragDown { .. })
    ));
}

#[test]
fn denied_tap_down_cannot_be_completed_by_a_later_physical_click() {
    let physical = [Action::Held(lmb())];
    let tap = [Action::Held(lmb())];
    let mut reducer = DeliveryReducer::new(config(
        &[(&physical, false)],
        &[(BindingKind::Tap, &tap)],
        true,
        true,
    ));
    start(&mut reducer, 1);
    ready_pointer(&mut reducer, 2);
    observe(
        &mut reducer,
        1,
        3,
        HeldUpdate::Unchanged,
        0,
        Some(Gesture {
            kind: BindingKind::Tap,
            tap_token: 0x2345,
        }),
    )
    .unwrap();
    let denied_down = held(reducer.next_action().unwrap().unwrap());
    assert!(denied_down.permits_drag);
    reducer
        .skip_action(denied_down.id, SkipReason::LocalDenial)
        .unwrap();

    for (sequence, active, direction) in [(4, 1, Direction::Down), (5, 0, Direction::Up)] {
        observe(
            &mut reducer,
            1,
            sequence,
            HeldUpdate::Replace(active),
            0,
            None,
        )
        .unwrap();
        let click = held(reducer.next_action().unwrap().unwrap());
        assert_eq!(click.operation.target, lmb());
        assert_eq!(click.operation.direction, direction);
        assert_ne!(click.id, denied_down.id);
        reducer.complete_action(click.id, true).unwrap();
    }
    assert!(!reducer.finish_completed_tap(|_| true));
    assert_eq!(
        reducer.apply(&Message::Drag {
            generation: 1,
            sequence: 6,
            connection_id: 11,
            captured_qpc: 120,
            tap_token: 0x2345,
            phase: DragPhase::Begin,
        }),
        Ok(ApplyOutcome::IgnoredUnadmittedDrag)
    );
    assert!(!reducer.has_inserted_mouse());
}

#[test]
fn a_physical_left_press_after_tap_discards_its_drag_permit() {
    let physical = [Action::Held(lmb())];
    let tap = [Action::Held(lmb())];
    let mut reducer = DeliveryReducer::new(config(
        &[(&physical, false)],
        &[(BindingKind::Tap, &tap)],
        true,
        true,
    ));
    start(&mut reducer, 1);
    ready_pointer(&mut reducer, 2);
    complete_tap(&mut reducer, 3, 70);
    assert!(reducer.finish_completed_tap(|_| true));

    observe(&mut reducer, 1, 4, HeldUpdate::Replace(1), 0, None).unwrap();
    let down = held(reducer.next_action().unwrap().unwrap());
    assert_eq!(
        (down.operation.target, down.operation.direction),
        (lmb(), Direction::Down)
    );
    reducer.complete_action(down.id, true).unwrap();
    observe(&mut reducer, 1, 5, HeldUpdate::Replace(0), 0, None).unwrap();
    let up = held(reducer.next_action().unwrap().unwrap());
    assert_eq!(up.operation.direction, Direction::Up);
    reducer.complete_action(up.id, true).unwrap();

    assert_eq!(
        reducer.apply(&Message::Drag {
            generation: 1,
            sequence: 6,
            connection_id: 11,
            captured_qpc: 120,
            tap_token: 70,
            phase: DragPhase::Begin,
        }),
        Ok(ApplyOutcome::IgnoredUnadmittedDrag)
    );
}

#[test]
fn drag_end_leaves_a_shared_physical_left_hold_inserted() {
    let physical = [Action::Held(lmb())];
    let tap = [Action::Held(lmb())];
    let mut reducer = DeliveryReducer::new(config(
        &[(&physical, false)],
        &[(BindingKind::Tap, &tap)],
        true,
        true,
    ));
    start(&mut reducer, 1);
    ready_pointer(&mut reducer, 2);
    complete_tap(&mut reducer, 3, 70);
    assert!(reducer.finish_completed_tap(|_| true));

    let ApplyOutcome::DragDown {
        operation,
        tap_token,
        ..
    } = reducer
        .apply(&Message::Drag {
            generation: 1,
            sequence: 4,
            connection_id: 11,
            captured_qpc: 120,
            tap_token: 70,
            phase: DragPhase::Begin,
        })
        .unwrap()
    else {
        panic!("the completed tap should authorize a drag");
    };
    reducer.complete_operation(operation.id, true).unwrap();
    assert!(reducer.install_drag_owner(tap_token));

    observe(&mut reducer, 1, 5, HeldUpdate::Replace(1), 0, None).unwrap();
    assert_eq!(reducer.next_action().unwrap(), None);
    assert_eq!(
        reducer.apply(&Message::Drag {
            generation: 1,
            sequence: 6,
            connection_id: 11,
            captured_qpc: 0,
            tap_token: 70,
            phase: DragPhase::End,
        }),
        Ok(ApplyOutcome::Applied)
    );
    assert_eq!(reducer.next_action().unwrap(), None);
    assert!(reducer.has_inserted_mouse());

    observe(&mut reducer, 1, 7, HeldUpdate::Replace(0), 0, None).unwrap();
    let up = held(reducer.next_action().unwrap().unwrap());
    assert_eq!(
        (up.operation.target, up.operation.direction),
        (lmb(), Direction::Up)
    );
    reducer.complete_action(up.id, true).unwrap();
}

#[test]
fn unrelated_scroll_and_wrong_cancel_keep_the_tap_drag_permit() {
    let tap = [Action::Held(lmb())];
    let mut reducer = DeliveryReducer::new(config_with_options(
        &[],
        &[(BindingKind::Tap, &tap)],
        true,
        true,
        true,
    ));
    start(&mut reducer, 1);
    reducer
        .apply(&Message::Baseline {
            generation: 1,
            sequence: 2,
            connection_id: 22,
            captured_qpc: 102,
        })
        .unwrap();
    ready_pointer(&mut reducer, 3);
    complete_tap(&mut reducer, 4, 900);
    assert!(reducer.finish_completed_tap(|_| true));

    assert_eq!(
        reducer.apply(&Message::Scroll {
            generation: 1,
            sequence: 5,
            connection_id: 22,
            captured_qpc: 106,
            steps: 1,
            axis: WheelAxis::Vertical,
        }),
        Ok(ApplyOutcome::IgnoredPointerOwner)
    );
    assert_eq!(
        reducer.apply(&Message::Drag {
            generation: 1,
            sequence: 6,
            connection_id: 11,
            captured_qpc: 0,
            tap_token: 901,
            phase: DragPhase::Cancel,
        }),
        Ok(ApplyOutcome::Applied)
    );
    assert!(matches!(
        reducer.apply(&Message::Drag {
            generation: 1,
            sequence: 7,
            connection_id: 11,
            captured_qpc: 120,
            tap_token: 900,
            phase: DragPhase::Begin,
        }),
        Ok(ApplyOutcome::DragDown { .. })
    ));
}
