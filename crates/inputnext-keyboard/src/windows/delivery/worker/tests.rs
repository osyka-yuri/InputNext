use super::super::super::power::PowerSnapshot;
use super::{
    ControlSnapshot, DownAdmission, RetryState, apply_message, apply_reducer, down_is_admitted,
    down_should_revoke_generation,
};
use inputnext_keyboard::{
    ApplyOutcome, DeliveryError, DeliveryReducer, Direction, KeyCode, Message, SOURCE_COUNT,
};

fn key(id: u16) -> KeyCode {
    match KeyCode::new(id) {
        Ok(key) => key,
        Err(error) => panic!("invalid fixture key: {}", error.id),
    }
}

fn reducer_with_three_inserted_keys(held_sources: u32) -> DeliveryReducer {
    let mut routes = [None; SOURCE_COUNT];
    routes[0] = Some(key(0x1c));
    routes[1] = Some(key(0x30));
    routes[2] = Some(key(0x31));
    let mut reducer = DeliveryReducer::new(routes);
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
        reducer.apply(&Message::Activity {
            generation: 1,
            sequence: 2,
            connection_id: 11,
            captured_qpc: 101,
            active_mask: 0b111,
        }),
        Ok(ApplyOutcome::Applied)
    );
    for expected in [0x1c, 0x30, 0x31] {
        let Ok(Some(operation)) = reducer.next_operation() else {
            panic!("expected initial key down");
        };
        assert_eq!(operation.direction, Direction::Down);
        assert_eq!(operation.key.id(), expected);
        assert_eq!(reducer.complete_operation(operation.id, true), Ok(()));
    }
    assert_eq!(
        reducer.apply(&Message::Activity {
            generation: 1,
            sequence: 3,
            connection_id: 11,
            captured_qpc: 102,
            active_mask: held_sources,
        }),
        Ok(ApplyOutcome::Applied)
    );
    reducer
}

#[test]
fn selected_down_is_rejected_after_generation_revocation() {
    let key = match KeyCode::new(0x1e) {
        Ok(key) => key,
        Err(error) => panic!("invalid fixture key: {}", error.id),
    };
    let mut routes = [None; SOURCE_COUNT];
    routes[0] = Some(key);
    let mut reducer = DeliveryReducer::new(routes);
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
        reducer.apply(&Message::Activity {
            generation: 7,
            sequence: 2,
            connection_id: 11,
            captured_qpc: 101,
            active_mask: 1,
        }),
        Ok(ApplyOutcome::Applied)
    );
    let selected_generation = reducer.generation();
    let Ok(Some(operation)) = reducer.next_operation() else {
        panic!("expected a selected down operation");
    };
    assert_eq!(operation.direction, Direction::Down);

    let before = ControlSnapshot {
        accepting: true,
        lease_until_ms: 1_000,
        lease_epoch: 0,
        power: PowerSnapshot::default(),
        power_stable: true,
        wake_failed: false,
        focus_epoch: 4,
        revoke_epoch: 8,
        reset_generation: 0,
    };
    let after = ControlSnapshot {
        revoke_epoch: 9,
        ..before
    };
    let pending_admission = DownAdmission {
        selected_generation,
        current_generation: Some(7),
        seen_focus_epoch: 4,
        seen_revoke_epoch: 8,
        seen_power: PowerSnapshot::default(),
        before,
        after,
        now_ms: 500,
        native_checks_passed: true,
    };
    assert!(!down_is_admitted(pending_admission));
    assert!(down_should_revoke_generation(pending_admission));

    let stale_reset = DownAdmission {
        after: ControlSnapshot {
            reset_generation: 6,
            ..before
        },
        ..pending_admission
    };
    assert!(!down_is_admitted(stale_reset));
    assert!(!down_should_revoke_generation(stale_reset));

    let expired_snapshot = DownAdmission {
        after: before,
        now_ms: 1_000,
        ..pending_admission
    };
    assert!(!down_is_admitted(expired_snapshot));
    let continuous_renewal = DownAdmission {
        after: ControlSnapshot {
            lease_until_ms: 1_150,
            ..before
        },
        ..expired_snapshot
    };
    assert!(!down_should_revoke_generation(continuous_renewal));

    assert_eq!(
        reducer.apply(&Message::Revoke { generation: 7 }),
        Ok(ApplyOutcome::Applied)
    );
    assert!(!down_is_admitted(DownAdmission {
        current_generation: reducer.generation(),
        ..pending_admission
    }));
    assert_eq!(reducer.complete_operation(operation.id, false), Ok(()));
    assert!(!reducer.has_inserted_keys());
}

#[test]
fn old_frames_do_not_replace_freshness_state_after_a_new_grant() {
    let mut reducer = DeliveryReducer::new([None; SOURCE_COUNT]);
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
        Message::Activity {
            generation: 1,
            sequence: 2,
            connection_id: 11,
            captured_qpc: 1,
            active_mask: 0,
        },
        Message::Retire {
            generation: 1,
            sequence: 3,
            connection_id: 11,
        },
        Message::TouchLost {
            generation: 1,
            sequence: 4,
            connection_id: 11,
        },
    ];
    let mut latest_frame_qpc = Some(200);
    for message in &old_frames {
        assert!(apply_message(
            &mut reducer,
            message,
            200,
            &mut latest_frame_qpc,
        ));
        assert_eq!(latest_frame_qpc, Some(200));
    }
}

#[test]
fn only_applied_timed_frames_update_freshness() {
    let mut reducer = DeliveryReducer::new([None; SOURCE_COUNT]);
    assert_eq!(
        reducer.apply(&Message::Grant { generation: 1 }),
        Ok(ApplyOutcome::Applied)
    );
    let mut latest_frame_qpc = None;
    assert!(apply_reducer(
        &mut reducer,
        &Message::Baseline {
            generation: 1,
            sequence: 1,
            connection_id: 11,
            captured_qpc: 100
        },
        Some(100),
        &mut latest_frame_qpc,
    ));
    assert_eq!(latest_frame_qpc, Some(100));

    for (sequence, connection_id, captured_qpc, accepted, expected_qpc) in [
        (1, 11, 120, true, 100),
        (2, 12, 130, false, 100),
        (2, 11, 140, true, 140),
    ] {
        assert_eq!(
            apply_reducer(
                &mut reducer,
                &Message::Activity {
                    generation: 1,
                    sequence,
                    connection_id,
                    captured_qpc,
                    active_mask: 0
                },
                Some(captured_qpc),
                &mut latest_frame_qpc,
            ),
            accepted
        );
        assert_eq!(latest_frame_qpc, Some(expected_qpc));
    }
    assert!(apply_message(
        &mut reducer,
        &Message::Retire {
            generation: 1,
            sequence: 3,
            connection_id: 11
        },
        100,
        &mut latest_frame_qpc,
    ));
    assert_eq!(latest_frame_qpc, Some(140));
}

#[test]
fn failed_release_pass_delays_without_admitting_the_repeated_key() {
    let mut reducer = reducer_with_three_inserted_keys(0b101);
    let mut retry = RetryState::default();

    let Ok(Some(failed_release)) = reducer.next_operation() else {
        panic!("expected first release");
    };
    assert_eq!(failed_release.key.id(), 0x30);
    assert_eq!(failed_release.direction, Direction::Up);
    assert_eq!(reducer.complete_operation(failed_release.id, false), Ok(()));
    assert_eq!(
        reducer.apply(&Message::Revoke { generation: 1 }),
        Ok(ApplyOutcome::Applied)
    );
    retry.failed_release(failed_release.key);

    // Revocation makes both held keys due, including the one across the cursor wrap.
    for expected in [0x31, 0x1c] {
        assert!(!retry.should_wait(10, &reducer));
        let Ok(Some(operation)) = reducer.next_operation() else {
            panic!("expected other release to run promptly");
        };
        assert_eq!(operation.direction, Direction::Up);
        assert_eq!(operation.key.id(), expected);
        assert_eq!(reducer.complete_operation(operation.id, true), Ok(()));
    }

    assert!(retry.should_wait(10, &reducer));
    assert_eq!(retry.deadline_ms(), Some(14));
    assert!(retry.should_wait(13, &reducer));
    assert_eq!(reducer.next_release_key(), Some(failed_release.key));
    assert_eq!(
        reducer.apply(&Message::Grant { generation: 2 }),
        Err(DeliveryError::CleanupPending)
    );
    assert!(reducer.has_inserted_keys());
    assert_eq!(reducer.generation(), None);

    assert!(!retry.should_wait(14, &reducer));
    let recovered = match reducer.next_operation() {
        Ok(Some(operation)) => operation,
        Ok(None) => panic!("expected the failed release to be retried"),
        Err(error) => panic!("retry selection failed: {error:?}"),
    };
    assert_eq!(recovered.id.get(), failed_release.id.get() + 3);
    assert_eq!(recovered.key, failed_release.key);
    assert_eq!(reducer.complete_operation(recovered.id, true), Ok(()));
    assert!(!reducer.has_inserted_keys());
    retry.clear_after_cleanup();
    assert_eq!(
        reducer.apply(&Message::Grant { generation: 2 }),
        Ok(ApplyOutcome::Applied)
    );
}

#[test]
fn failed_down_with_cleanup_debt_is_prompt_but_without_debt_backs_off() {
    let reducer = DeliveryReducer::new([None; SOURCE_COUNT]);
    let mut retry = RetryState::default();
    retry.failed_down(true, 100);
    assert!(!retry.should_wait(100, &reducer));
    assert_eq!(retry.deadline_ms(), None);

    retry.failed_down(false, 100);
    assert!(retry.should_wait(100, &reducer));
    assert_eq!(retry.deadline_ms(), Some(104));
    assert!(retry.should_wait(103, &reducer));
    assert!(!retry.should_wait(104, &reducer));
}

#[test]
fn failed_down_revoke_makes_existing_inserted_keys_release_promptly() {
    let mut routes = [None; SOURCE_COUNT];
    routes[0] = Some(key(0x1c));
    routes[1] = Some(key(0x30));
    let mut reducer = DeliveryReducer::new(routes);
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
        reducer.apply(&Message::Activity {
            generation: 1,
            sequence: 2,
            connection_id: 11,
            captured_qpc: 101,
            active_mask: 0b01,
        }),
        Ok(ApplyOutcome::Applied)
    );
    let first_down = match reducer.next_operation() {
        Ok(Some(operation)) => operation,
        Ok(None) => panic!("expected first key down"),
        Err(error) => panic!("first key selection failed: {error:?}"),
    };
    assert_eq!(first_down.key.id(), 0x1c);
    assert_eq!(reducer.complete_operation(first_down.id, true), Ok(()));

    assert_eq!(
        reducer.apply(&Message::Activity {
            generation: 1,
            sequence: 3,
            connection_id: 11,
            captured_qpc: 102,
            active_mask: 0b11,
        }),
        Ok(ApplyOutcome::Applied)
    );
    let failed_down = match reducer.next_operation() {
        Ok(Some(operation)) => operation,
        Ok(None) => panic!("expected second key down"),
        Err(error) => panic!("second key selection failed: {error:?}"),
    };
    assert_eq!(failed_down.direction, Direction::Down);
    assert_eq!(failed_down.key.id(), 0x30);
    assert_eq!(reducer.complete_operation(failed_down.id, false), Ok(()));
    assert_eq!(
        reducer.apply(&Message::Revoke { generation: 1 }),
        Ok(ApplyOutcome::Applied)
    );

    let mut retry = RetryState::default();
    retry.failed_down(reducer.has_inserted_keys(), 200);
    assert!(!retry.should_wait(200, &reducer));
    let release = match reducer.next_operation() {
        Ok(Some(operation)) => operation,
        Ok(None) => panic!("expected existing key release"),
        Err(error) => panic!("release selection failed: {error:?}"),
    };
    assert_eq!(release.direction, Direction::Up);
    assert_eq!(release.key.id(), 0x1c);
}

#[test]
fn failed_release_pass_backoff_is_bounded_and_increases() {
    let a = key(0x1c);
    let mut reducer = reducer_with_three_inserted_keys(0);
    let mut retry = RetryState::default();
    let mut now_ms = 1_000;
    let mut revoked = false;

    for delay in [4, 16, 64, 250, 250] {
        for _ in 0..3 {
            assert!(!retry.should_wait(now_ms, &reducer));
            let operation = match reducer.next_operation() {
                Ok(Some(operation)) => operation,
                Ok(None) => panic!("expected a release in the failed pass"),
                Err(error) => panic!("release selection failed: {error:?}"),
            };
            assert_eq!(operation.direction, Direction::Up);
            assert_eq!(reducer.complete_operation(operation.id, false), Ok(()));
            if !revoked {
                assert_eq!(
                    reducer.apply(&Message::Revoke { generation: 1 }),
                    Ok(ApplyOutcome::Applied)
                );
                revoked = true;
            }
            retry.failed_release(operation.key);
        }
        assert!(retry.should_wait(now_ms, &reducer));
        let deadline = now_ms + delay;
        assert_eq!(retry.deadline_ms(), Some(deadline));
        assert!(retry.should_wait(deadline - 1, &reducer));
        assert!(!retry.should_wait(deadline, &reducer));
        now_ms = deadline + 1;
    }
    assert_eq!(reducer.next_release_key(), Some(a));
}
