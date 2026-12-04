mod recovery;

use super::super::super::power::PowerSnapshot;
use super::admission::{ControlSnapshot, ObservedAuthority};
use super::frames::{FrameAction, FrameError, PointerMove, apply_message, sanitize_observation};
use super::native_delivery::Delivery;
use super::{Control, WorkerNotifications, WorkerOutput};
use crate::windows::delivery::tests::configuration;
use crate::windows::{native::WakeEvents, power::PowerState};
use inputnext_delivery::{
    Action, ApplyOutcome, BindingKind, DeliveryReducer, Direction, DragPhase, Gesture, HeldUpdate,
    KeyCode, Message, Observation, PendingAction, SessionConfiguration, Target,
};

fn key(id: u16) -> KeyCode {
    match KeyCode::new(id) {
        Ok(key) => key,
        Err(error) => panic!("invalid fixture key: {}", error.id),
    }
}

fn empty_configuration(pointer: bool, drag: bool) -> SessionConfiguration {
    configuration(&[], &[], pointer, false, drag)
}

fn next_held(reducer: &mut DeliveryReducer) -> inputnext_delivery::PendingOperation {
    match reducer.next_action() {
        Ok(Some(PendingAction::Held(operation))) => operation,
        Ok(Some(PendingAction::Wheel(_))) => panic!("expected a held action"),
        Ok(None) => panic!("expected a pending held action"),
        Err(error) => panic!("action selection failed: {error:?}"),
    }
}

#[test]
fn selected_down_is_rejected_after_generation_revocation() {
    let target = Target::Key(key(0x1e));
    let mut reducer = DeliveryReducer::new(configuration(
        &[&[Action::Held(target)]],
        &[],
        false,
        false,
        false,
    ));
    assert_eq!(
        reducer.apply(&Message::Grant { generation: 7 }),
        Ok(ApplyOutcome::Applied)
    );
    assert_eq!(
        reducer.apply(&Message::Baseline {
            generation: 7,
            sequence: 1,
            connection_id: 11,
            captured_qpc: 100,
        }),
        Ok(ApplyOutcome::Applied)
    );
    assert_eq!(
        reducer.apply(&Message::Observation(Observation {
            generation: 7,
            sequence: 2,
            connection_id: 11,
            captured_qpc: 101,
            held: HeldUpdate::Replace(1),
            wheel_edges: 0,
            gesture: None,
        })),
        Ok(ApplyOutcome::Applied)
    );
    let PendingAction::Held(operation) = reducer
        .next_action()
        .unwrap_or_else(|error| panic!("operation selection failed: {error:?}"))
        .unwrap_or_else(|| panic!("expected a selected down operation"))
    else {
        panic!("expected a held operation");
    };
    assert_eq!(operation.operation.direction, Direction::Down);

    let seen_authority = ObservedAuthority {
        focus_epoch: 4,
        revoke_epoch: 8,
        power: PowerSnapshot::default(),
    };
    let before = ControlSnapshot {
        authority: seen_authority,
        accepting: true,
        lease_until_ms: 1_000,
        lease_epoch: 0,
        power_stable: true,
        wake_failed: false,
        reset_generation: 0,
    };
    let after = ControlSnapshot {
        authority: ObservedAuthority {
            revoke_epoch: 9,
            ..seen_authority
        },
        ..before
    };
    assert!(!before.stable_during_probe(after));
    assert!(!after.is_current(seen_authority, 500));

    assert_eq!(
        reducer.apply(&Message::Revoke { generation: 7 }),
        Ok(ApplyOutcome::Applied)
    );
    assert_eq!(reducer.complete_action(operation.id, false), Ok(()));
    assert!(!reducer.has_inserted_targets());
}

#[test]
fn control_snapshots_accept_renewals_and_detect_expiry_or_authority_changes() {
    let seen_authority = ObservedAuthority {
        focus_epoch: 4,
        revoke_epoch: 8,
        power: PowerSnapshot::default(),
    };
    let before = ControlSnapshot {
        authority: seen_authority,
        accepting: true,
        lease_until_ms: 1_000,
        lease_epoch: 0,
        power_stable: true,
        wake_failed: false,
        reset_generation: 0,
    };
    assert!(before.is_current(seen_authority, 500));

    let renewed = ControlSnapshot {
        lease_until_ms: 1_150,
        ..before
    };
    assert!(before.stable_during_probe(renewed));
    assert!(renewed.is_current(seen_authority, 1_001));

    let stale_reset = ControlSnapshot {
        reset_generation: 1,
        ..before
    };
    assert!(before.stable_during_probe(stale_reset));

    let expired = ControlSnapshot {
        lease_until_ms: 1_000,
        ..before
    };
    assert!(!expired.is_current(seen_authority, 1_000));

    let changed_power = ControlSnapshot {
        authority: ObservedAuthority {
            power: PowerSnapshot {
                epoch: 1,
                suspended: false,
            },
            ..seen_authority
        },
        lease_epoch: 1,
        ..before
    };
    assert!(!before.stable_during_probe(changed_power));
}

#[test]
fn old_frames_do_not_replace_freshness_state_after_a_new_grant() {
    let mut reducer = DeliveryReducer::new(empty_configuration(false, false));
    assert_eq!(
        reducer.apply(&Message::Grant { generation: 1 }),
        Ok(ApplyOutcome::Applied)
    );
    assert_eq!(
        reducer.apply(&Message::Revoke { generation: 1 }),
        Ok(ApplyOutcome::Applied)
    );
    assert_eq!(
        reducer.apply(&Message::Grant { generation: 2 }),
        Ok(ApplyOutcome::Applied)
    );
    let old_frames = [
        Message::Baseline {
            generation: 1,
            sequence: 1,
            connection_id: 11,
            captured_qpc: 1,
        },
        Message::Retire {
            generation: 1,
            sequence: 2,
            connection_id: 11,
        },
        Message::PointerReady {
            generation: 1,
            sequence: 3,
            connection_id: 11,
            captured_qpc: 1,
        },
        Message::PointerLost {
            generation: 1,
            sequence: 4,
            connection_id: 11,
        },
    ];
    let mut latest_frame_qpc = Some(200);
    for message in &old_frames {
        assert!(!reducer.is_current_frame(1, 1));
        assert_eq!(
            apply_message(&mut reducer, message, 200, &mut latest_frame_qpc, &|| {
                panic!("a retired generation must not need the clock")
            }),
            Ok(None)
        );
        assert_eq!(latest_frame_qpc, Some(200));
    }
}

#[test]
fn only_applied_timed_frames_update_freshness() {
    let mut reducer = DeliveryReducer::new(empty_configuration(true, false));
    assert_eq!(
        reducer.apply(&Message::Grant { generation: 1 }),
        Ok(ApplyOutcome::Applied)
    );
    let mut latest_frame_qpc = None;
    let clock = || Ok((150, 1_000));
    assert_eq!(
        apply_message(
            &mut reducer,
            &Message::Baseline {
                generation: 1,
                sequence: 1,
                connection_id: 11,
                captured_qpc: 100,
            },
            100,
            &mut latest_frame_qpc,
            &clock,
        ),
        Ok(None)
    );
    assert_eq!(latest_frame_qpc, Some(100));
    assert_eq!(
        apply_message(
            &mut reducer,
            &Message::PointerReady {
                generation: 1,
                sequence: 2,
                connection_id: 11,
                captured_qpc: 120,
            },
            100,
            &mut latest_frame_qpc,
            &clock,
        ),
        Ok(None)
    );
    assert_eq!(latest_frame_qpc, Some(100));
    assert_eq!(
        apply_message(
            &mut reducer,
            &Message::Move {
                generation: 1,
                sequence: 3,
                connection_id: 11,
                captured_qpc: 140,
                dx: 5,
                dy: 3,
                tap_token: 0,
            },
            100,
            &mut latest_frame_qpc,
            &clock,
        ),
        Ok(Some(FrameAction::PointerMove(PointerMove {
            generation: 1,
            captured_qpc: 140,
            dx: 5,
            dy: 3,
        })))
    );
    assert_eq!(latest_frame_qpc, Some(100));
}

#[test]
fn pointer_ready_and_motion_use_different_deadlines_without_refreshing_keyboard_state() {
    let mut reducer = DeliveryReducer::new(empty_configuration(true, false));
    assert_eq!(
        reducer.apply(&Message::Grant { generation: 1 }),
        Ok(ApplyOutcome::Applied)
    );
    assert_eq!(
        reducer.apply(&Message::Baseline {
            generation: 1,
            sequence: 1,
            connection_id: 11,
            captured_qpc: 9_750,
        }),
        Ok(ApplyOutcome::Applied)
    );

    let read_qpc = || Ok((10_000, 1_000));
    let mut latest_frame_qpc = Some(9_750);
    let ready = |captured_qpc| Message::PointerReady {
        generation: 1,
        sequence: 2,
        connection_id: 11,
        captured_qpc,
    };
    for (captured_qpc, cut) in [(9_750, 9_750), (9_960, 9_961)] {
        assert_eq!(
            apply_message(
                &mut reducer,
                &ready(captured_qpc),
                cut,
                &mut latest_frame_qpc,
                &read_qpc,
            ),
            Err(FrameError::Rejected)
        );
        assert!(!reducer.pointer_is_ready(11));
    }
    assert_eq!(
        apply_message(
            &mut reducer,
            &ready(9_960),
            9_750,
            &mut latest_frame_qpc,
            &read_qpc,
        ),
        Ok(None)
    );
    assert!(reducer.pointer_is_ready(11));

    let movement = |captured_qpc| Message::Move {
        generation: 1,
        sequence: 3,
        connection_id: 11,
        captured_qpc,
        dx: 5,
        dy: 3,
        tap_token: 0,
    };
    for (captured_qpc, cut) in [(9_980, 9_750), (9_999, 10_000)] {
        assert_eq!(
            apply_message(
                &mut reducer,
                &movement(captured_qpc),
                cut,
                &mut latest_frame_qpc,
                &read_qpc,
            ),
            Ok(None)
        );
    }
    assert_eq!(
        apply_message(
            &mut reducer,
            &movement(9_981),
            9_750,
            &mut latest_frame_qpc,
            &read_qpc,
        ),
        Ok(Some(FrameAction::PointerMove(PointerMove {
            generation: 1,
            captured_qpc: 9_981,
            dx: 5,
            dy: 3,
        })))
    );
    assert_eq!(latest_frame_qpc, Some(9_750));
}

#[test]
fn qpc_failure_before_drag_admission_does_not_leave_a_direct_operation_in_flight() {
    let left = inputnext_delivery::MouseButton::from_id(1)
        .unwrap_or_else(|| panic!("the left mouse button id must be valid"));
    let target = Target::Mouse(left);
    let mut reducer = DeliveryReducer::new(configuration(
        &[],
        &[(BindingKind::Tap, &[Action::Held(target)])],
        true,
        false,
        true,
    ));
    assert_eq!(
        reducer.apply(&Message::Grant { generation: 1 }),
        Ok(ApplyOutcome::Applied)
    );
    assert_eq!(
        reducer.apply(&Message::Baseline {
            generation: 1,
            sequence: 1,
            connection_id: 11,
            captured_qpc: 100,
        }),
        Ok(ApplyOutcome::Applied)
    );
    assert_eq!(
        reducer.apply(&Message::PointerReady {
            generation: 1,
            sequence: 2,
            connection_id: 11,
            captured_qpc: 100,
        }),
        Ok(ApplyOutcome::Applied)
    );
    assert_eq!(
        reducer.apply(&Message::Observation(Observation {
            generation: 1,
            sequence: 3,
            connection_id: 11,
            captured_qpc: 110,
            held: HeldUpdate::Unchanged,
            wheel_edges: 0,
            gesture: Some(Gesture {
                kind: BindingKind::Tap,
                tap_token: 42,
            }),
        })),
        Ok(ApplyOutcome::Applied)
    );
    let tap_down = next_held(&mut reducer);
    assert!(tap_down.permits_drag);
    assert_eq!(reducer.complete_action(tap_down.id, true), Ok(()));
    let tap_up = next_held(&mut reducer);
    assert_eq!(tap_up.operation.direction, Direction::Up);
    assert_eq!(reducer.complete_action(tap_up.id, true), Ok(()));
    assert!(reducer.finish_completed_tap(|_| true));

    let mut latest_frame_qpc = Some(110);
    assert_eq!(
        super::frames::apply_message_with_epoch(
            &mut reducer,
            &Message::Drag {
                generation: 1,
                sequence: 4,
                connection_id: 11,
                captured_qpc: 120,
                tap_token: 42,
                phase: DragPhase::Begin,
            },
            100,
            &mut latest_frame_qpc,
            0,
            &|| Err(std::io::Error::other("clock unavailable")),
        ),
        Err(FrameError::ClockUnavailable)
    );
    assert_eq!(
        reducer.apply(&Message::Revoke { generation: 1 }),
        Ok(ApplyOutcome::Applied)
    );
    assert_eq!(reducer.next_action(), Ok(None));
    assert_eq!(
        reducer.apply(&Message::Grant { generation: 2 }),
        Ok(ApplyOutcome::Applied)
    );
}

#[test]
fn qpc_failure_is_distinct_from_expiry_and_touch_drop_needs_no_clock() {
    let config = configuration(
        &[&[Action::Held(Target::Key(key(0x1e)))]],
        &[],
        false,
        false,
        false,
    );
    let frame = |held, captured_qpc| {
        Message::Observation(Observation {
            generation: 1,
            sequence: 2,
            connection_id: 11,
            captured_qpc,
            held,
            wheel_edges: 0,
            gesture: None,
        })
    };
    let mut held = frame(HeldUpdate::Replace(1), 101);
    let clock_failure = || Err(std::io::Error::other("clock unavailable"));
    assert_eq!(
        sanitize_observation(
            &mut held,
            100,
            Some(1),
            true,
            false,
            &config,
            &clock_failure
        ),
        Err(FrameError::ClockUnavailable)
    );
    assert_eq!(
        sanitize_observation(&mut held, 100, Some(1), true, false, &config, &|| Ok((
            400, 1_000
        ))),
        Err(FrameError::Rejected)
    );
    let mut drop_touch = frame(HeldUpdate::DropTouch, 0);
    let result = sanitize_observation(&mut drop_touch, 100, Some(1), true, false, &config, &|| {
        panic!("a bare DropTouch must not read QPC")
    });
    assert!(result.is_ok_and(|sanitized| !sanitized.discard_effects));
    assert_eq!(drop_touch, frame(HeldUpdate::DropTouch, 0));
}

#[test]
fn invalid_drag_completion_fails_closed_and_preserves_confirmed_releases() -> std::io::Result<()> {
    use std::sync::{Arc, atomic::Ordering, mpsc::sync_channel};

    let target = Target::Key(key(0x1e));
    let mut reducer = DeliveryReducer::new(configuration(
        &[&[Action::Held(target)]],
        &[],
        false,
        false,
        false,
    ));
    assert_eq!(
        reducer.apply(&Message::Grant { generation: 1 }),
        Ok(ApplyOutcome::Applied)
    );
    assert_eq!(
        reducer.apply(&Message::Baseline {
            generation: 1,
            sequence: 1,
            connection_id: 11,
            captured_qpc: 100,
        }),
        Ok(ApplyOutcome::Applied)
    );
    assert_eq!(
        reducer.apply(&Message::Observation(Observation {
            generation: 1,
            sequence: 2,
            connection_id: 11,
            captured_qpc: 101,
            held: HeldUpdate::Replace(1),
            wheel_edges: 0,
            gesture: None,
        })),
        Ok(ApplyOutcome::Applied)
    );
    let down = next_held(&mut reducer);
    assert_eq!(reducer.complete_action(down.id, true), Ok(()));
    let wakes = Arc::new(WakeEvents::new()?);
    let control = Control::new(Arc::new(PowerState::default()), Arc::clone(&wakes));
    let (sender, output) = sync_channel(2);
    let notifications = WorkerNotifications { sender, wakes };
    let mut delivery = Delivery::new(
        reducer,
        &control,
        &notifications,
        control.snapshot().authority,
        &|| 0,
    );

    assert!(!delivery.complete_drag_operation(down.id, true));
    assert!(control.failed.load(Ordering::Acquire));
    assert!(control.terminal.load(Ordering::Acquire));
    assert!(matches!(
        output.try_recv(),
        Ok(WorkerOutput::Message(Message::Revoke { generation: 1 }))
    ));
    let up = next_held(&mut delivery.reducer);
    assert_eq!(
        (up.operation.target, up.operation.direction),
        (target, Direction::Up)
    );
    assert_eq!(delivery.reducer.complete_action(up.id, true), Ok(()));
    assert!(!delivery.reducer.has_inserted_targets());
    Ok(())
}
