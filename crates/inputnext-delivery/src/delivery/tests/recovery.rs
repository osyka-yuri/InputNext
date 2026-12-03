use super::super::{
    ApplyOutcome, DeliveryError, DeliveryReducer, Direction, OperationSource, PendingAction,
    SkipReason,
};
use super::{config, held, key, lmb, observe, start};
use crate::targets::{Action, WheelDirection};
use crate::wire::{BindingKind, Gesture, HeldUpdate, Message};
use std::vec::Vec;

#[test]
fn a_successful_retry_restores_reverse_press_order_for_later_releases() {
    let a = key(0x1e);
    let b = key(0x20);
    let c = key(0x21);
    let mut reducer = DeliveryReducer::new(config(
        &[
            (&[Action::Held(a)], false),
            (&[Action::Held(b)], false),
            (&[Action::Held(c)], false),
        ],
        &[],
        false,
        false,
    ));
    start(&mut reducer, 1);
    observe(&mut reducer, 1, 2, HeldUpdate::Replace(0b011), 0, None).unwrap();
    for target in [a, b] {
        let pending = held(reducer.next_action().unwrap().unwrap());
        assert_eq!(pending.operation.target, target);
        reducer.complete_action(pending.id, true).unwrap();
    }

    observe(&mut reducer, 1, 3, HeldUpdate::Replace(0b001), 0, None).unwrap();
    for succeeded in [false, true] {
        let pending = held(reducer.next_action().unwrap().unwrap());
        assert_eq!(
            (pending.operation.target, pending.operation.direction),
            (b, Direction::Up)
        );
        reducer.complete_action(pending.id, succeeded).unwrap();
    }
    assert_eq!(reducer.next_action().unwrap(), None);

    observe(&mut reducer, 1, 4, HeldUpdate::Replace(0b101), 0, None).unwrap();
    let pending = held(reducer.next_action().unwrap().unwrap());
    assert_eq!(
        (pending.operation.target, pending.operation.direction),
        (c, Direction::Down)
    );
    reducer.complete_action(pending.id, true).unwrap();

    observe(&mut reducer, 1, 5, HeldUpdate::Replace(0), 0, None).unwrap();
    for target in [c, a] {
        let pending = held(reducer.next_action().unwrap().unwrap());
        assert_eq!(
            (pending.operation.target, pending.operation.direction),
            (target, Direction::Up)
        );
        reducer.complete_action(pending.id, true).unwrap();
    }
    assert_eq!(reducer.next_action().unwrap(), None);
}

#[test]
fn invalidated_shared_down_waits_for_transient_up_before_physical_continuation() {
    let persistent = key(0x20);
    let transient = key(0x1e);
    let physical = [Action::Held(persistent)];
    let gesture = [Action::Held(transient), Action::Held(persistent)];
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
    observe(
        &mut reducer,
        1,
        3,
        HeldUpdate::Replace(1),
        0,
        Some(Gesture {
            kind: BindingKind::SwipeLeft,
            tap_token: 0,
        }),
    )
    .unwrap();

    let transient_down = held(reducer.next_action().unwrap().unwrap());
    assert_eq!(transient_down.operation.target, transient);
    reducer.complete_action(transient_down.id, true).unwrap();
    let physical_down = held(reducer.next_action().unwrap().unwrap());
    assert_eq!(physical_down.operation.target, persistent);
    assert_eq!(physical_down.source, OperationSource::Physical);
    reducer
        .skip_action(physical_down.id, SkipReason::ContactInvalidated)
        .unwrap();
    reducer.cancel_contact(11);

    let transient_up = held(reducer.next_action().unwrap().unwrap());
    assert_eq!(transient_up.operation.target, transient);
    assert_eq!(transient_up.operation.direction, Direction::Up);
    reducer.complete_action(transient_up.id, true).unwrap();
    let physical_down = held(reducer.next_action().unwrap().unwrap());
    assert_eq!(physical_down.operation.target, persistent);
    assert_eq!(physical_down.operation.direction, Direction::Down);
    assert_eq!(physical_down.source, OperationSource::Physical);
    reducer.complete_action(physical_down.id, true).unwrap();
    assert_eq!(reducer.next_action().unwrap(), None);
}

#[test]
fn late_contact_down_after_revoke_creates_cleanup_debt_without_touching_cleared_plan() {
    let actions = [Action::Held(key(0x1e))];
    let mut reducer = DeliveryReducer::new(config(
        &[],
        &[(BindingKind::SwipeLeft, &actions)],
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
    observe(
        &mut reducer,
        1,
        3,
        HeldUpdate::Unchanged,
        0,
        Some(Gesture {
            kind: BindingKind::SwipeLeft,
            tap_token: 0,
        }),
    )
    .unwrap();
    let pending = held(reducer.next_action().unwrap().unwrap());
    assert_eq!(pending.operation.direction, Direction::Down);
    assert_eq!(
        reducer.apply(&Message::Revoke { generation: 1 }),
        Ok(ApplyOutcome::Applied)
    );
    assert_eq!(
        reducer.apply(&Message::Grant { generation: 2 }),
        Err(DeliveryError::CleanupPending)
    );

    reducer.complete_action(pending.id, true).unwrap();
    let cleanup = held(reducer.next_action().unwrap().unwrap());
    assert_eq!(cleanup.operation.direction, Direction::Up);
    assert_eq!(cleanup.operation.target, key(0x1e));
    reducer.complete_action(cleanup.id, true).unwrap();
    assert_eq!(reducer.next_action().unwrap(), None);
    assert_eq!(
        reducer.apply(&Message::Grant { generation: 2 }),
        Ok(ApplyOutcome::Applied)
    );
    reducer
        .apply(&Message::Baseline {
            generation: 2,
            sequence: 1,
            connection_id: 11,
            captured_qpc: 200,
        })
        .unwrap();
    assert_eq!(reducer.next_action().unwrap(), None);
}

#[test]
fn outstanding_contact_wheel_blocks_grant_and_is_consumed_once_after_revoke() {
    let actions = [Action::Wheel(WheelDirection::Left)];
    let mut reducer = DeliveryReducer::new(config(
        &[],
        &[(BindingKind::SwipeLeft, &actions)],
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
    observe(
        &mut reducer,
        1,
        3,
        HeldUpdate::Unchanged,
        0,
        Some(Gesture {
            kind: BindingKind::SwipeLeft,
            tap_token: 0,
        }),
    )
    .unwrap();
    let PendingAction::Wheel(pending) = reducer.next_action().unwrap().unwrap() else {
        panic!("gesture wheel should be pending")
    };
    reducer.apply(&Message::Revoke { generation: 1 }).unwrap();
    assert_eq!(
        reducer.apply(&Message::Grant { generation: 2 }),
        Err(DeliveryError::CleanupPending)
    );
    reducer.complete_action(pending.id, true).unwrap();
    assert_eq!(
        reducer.apply(&Message::Grant { generation: 2 }),
        Ok(ApplyOutcome::Applied)
    );
    reducer
        .apply(&Message::Baseline {
            generation: 2,
            sequence: 1,
            connection_id: 11,
            captured_qpc: 200,
        })
        .unwrap();
    assert_eq!(reducer.next_action().unwrap(), None);
}

#[test]
fn local_denial_suppresses_mouse_until_neutral() {
    let rule = [Action::Held(lmb())];
    let mut reducer = DeliveryReducer::new(config(&[(&rule, false)], &[], false, false));
    start(&mut reducer, 1);
    observe(&mut reducer, 1, 2, HeldUpdate::Replace(1), 0, None).unwrap();
    let down = held(reducer.next_action().unwrap().unwrap());
    reducer
        .skip_action(down.id, SkipReason::LocalDenial)
        .unwrap();
    assert_eq!(reducer.next_action().unwrap(), None);
    observe(&mut reducer, 1, 3, HeldUpdate::Replace(0), 0, None).unwrap();
    observe(&mut reducer, 1, 4, HeldUpdate::Replace(1), 0, None).unwrap();
    assert_eq!(
        held(reducer.next_action().unwrap().unwrap())
            .operation
            .direction,
        Direction::Down
    );
}

#[test]
fn activation_failures_and_release_failures_preserve_only_confirmed_debt() {
    let ctrl = key(0x1d);
    let f5 = key(0x3f);
    let rule = [
        Action::Held(ctrl),
        Action::Wheel(WheelDirection::Down),
        Action::Held(f5),
        Action::Held(lmb()),
    ];
    let config = config(&[(&rule, false)], &[], false, false);
    for failure_position in 0..4 {
        let mut reducer = DeliveryReducer::new(config.clone());
        start(&mut reducer, 1);
        observe(&mut reducer, 1, 2, HeldUpdate::Replace(1), 0, None).unwrap();
        let mut confirmed = Vec::new();
        for position in 0..=failure_position {
            match reducer.next_action().unwrap().expect("next planned action") {
                PendingAction::Wheel(wheel) => {
                    assert_eq!(position, 1);
                    reducer
                        .complete_action(wheel.id, position != failure_position)
                        .unwrap();
                }
                PendingAction::Held(pending) => {
                    reducer
                        .complete_action(pending.id, position != failure_position)
                        .unwrap();
                    if position != failure_position {
                        confirmed.push(pending.operation.target);
                    }
                }
            }
        }
        reducer.apply(&Message::Revoke { generation: 1 }).unwrap();
        let mut releases = Vec::new();
        while let Some(action) = reducer.next_action().unwrap() {
            let up = held(action);
            assert_eq!(up.operation.direction, Direction::Up);
            releases.push(up.operation.target);
            reducer.complete_action(up.id, true).unwrap();
        }
        confirmed.reverse();
        assert_eq!(
            releases, confirmed,
            "failed start at action {failure_position}"
        );
        assert!(!reducer.has_inserted_targets());
        start(&mut reducer, 2);
        assert_eq!(
            reducer.next_action().unwrap(),
            None,
            "old wheel does not replay"
        );
    }

    for failure_position in 0..3 {
        let mut reducer = DeliveryReducer::new(config.clone());
        start(&mut reducer, 1);
        observe(&mut reducer, 1, 2, HeldUpdate::Replace(1), 0, None).unwrap();
        while let Some(action) = reducer.next_action().unwrap() {
            match action {
                PendingAction::Wheel(wheel) => reducer.complete_action(wheel.id, true).unwrap(),
                PendingAction::Held(pending) => reducer.complete_action(pending.id, true).unwrap(),
            }
        }
        observe(&mut reducer, 1, 3, HeldUpdate::Replace(0), 0, None).unwrap();
        let mut failed = false;
        for position in 0..=failure_position {
            let up = held(reducer.next_action().unwrap().unwrap());
            assert_eq!(up.operation.direction, Direction::Up);
            let succeeded = position != failure_position;
            reducer.complete_action(up.id, succeeded).unwrap();
            failed |= !succeeded;
        }
        assert!(failed);
        reducer.apply(&Message::Revoke { generation: 1 }).unwrap();
        let mut attempted = 0;
        while let Some(action) = reducer.next_action().unwrap() {
            let up = held(action);
            assert_eq!(up.operation.direction, Direction::Up);
            attempted += 1;
            reducer.complete_action(up.id, true).unwrap();
        }
        assert_eq!(
            attempted,
            3 - failure_position,
            "failed Up debt position {failure_position}"
        );
        assert!(!reducer.has_inserted_targets());
    }
}
