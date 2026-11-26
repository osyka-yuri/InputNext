use inputnext_keyboard::{
    ApplyOutcome, CompletionError, DeliveryError, DeliveryReducer, Direction, KeyCode, Message,
    OperationId, SOURCE_COUNT,
};

fn key(id: u16) -> KeyCode {
    match KeyCode::new(id) {
        Ok(key) => key,
        Err(error) => panic!("invalid fixture key: {}", error.id),
    }
}

fn routes(entries: &[(usize, u16)]) -> [Option<KeyCode>; SOURCE_COUNT] {
    let mut result = [None; SOURCE_COUNT];
    for (source, code) in entries {
        result[*source] = Some(key(*code));
    }
    result
}

fn apply(reducer: &mut DeliveryReducer, message: &Message) -> ApplyOutcome {
    match reducer.apply(message) {
        Ok(outcome) => outcome,
        Err(error) => panic!("fixture message rejected: {error:?}"),
    }
}

fn operation(reducer: &mut DeliveryReducer) -> inputnext_keyboard::Operation {
    match reducer.next_operation() {
        Ok(Some(operation)) => operation,
        Ok(None) => panic!("expected a delivery operation"),
        Err(error) => panic!("operation selection failed: {error:?}"),
    }
}

fn complete(reducer: &mut DeliveryReducer, id: OperationId, succeeded: bool) {
    if let Err(error) = reducer.complete_operation(id, succeeded) {
        panic!("operation completion failed: {error:?}");
    }
}

fn activate(reducer: &mut DeliveryReducer, generation: u64) {
    assert_eq!(
        apply(reducer, &Message::Grant { generation }),
        ApplyOutcome::Applied
    );
}

fn baseline(reducer: &mut DeliveryReducer, generation: u64, sequence: u64, id: u64) {
    assert_eq!(
        apply(
            reducer,
            &Message::Baseline {
                generation,
                sequence,
                connection_id: id,
                captured_qpc: 100,
            },
        ),
        ApplyOutcome::Applied
    );
}

fn reducer_with_active_key() -> DeliveryReducer {
    let mut reducer = DeliveryReducer::new(routes(&[(0, 0x1c)]));
    activate(&mut reducer, 1);
    baseline(&mut reducer, 1, 1, 11);
    assert_eq!(
        apply(
            &mut reducer,
            &Message::Activity {
                generation: 1,
                sequence: 2,
                connection_id: 11,
                captured_qpc: 101,
                active_mask: 1,
            },
        ),
        ApplyOutcome::Applied
    );
    reducer
}

#[test]
fn one_full_frame_transfers_same_key_between_sources_without_an_edge() {
    let mut reducer = DeliveryReducer::new(routes(&[(0, 0x1c), (1, 0x1c)]));
    activate(&mut reducer, 1);
    baseline(&mut reducer, 1, 1, 10);
    assert_eq!(
        apply(
            &mut reducer,
            &Message::Activity {
                generation: 1,
                sequence: 2,
                connection_id: 10,
                captured_qpc: 101,
                active_mask: 1,
            },
        ),
        ApplyOutcome::Applied
    );

    let down = operation(&mut reducer);
    assert_eq!(down.direction, Direction::Down);
    assert_eq!(down.key.id(), 0x1c);
    complete(&mut reducer, down.id, true);

    assert_eq!(
        apply(
            &mut reducer,
            &Message::Activity {
                generation: 1,
                sequence: 3,
                connection_id: 10,
                captured_qpc: 102,
                active_mask: 2,
            },
        ),
        ApplyOutcome::Applied
    );
    assert_eq!(reducer.next_operation(), Ok(None));
    assert!(reducer.has_inserted_keys());
}

#[test]
fn overlapping_connections_hold_until_the_last_source_retires() {
    let mut reducer = DeliveryReducer::new(routes(&[(0, 0x57)]));
    activate(&mut reducer, 1);
    baseline(&mut reducer, 1, 1, 10);
    baseline(&mut reducer, 1, 2, 20);
    assert_eq!(
        apply(
            &mut reducer,
            &Message::Activity {
                generation: 1,
                sequence: 3,
                connection_id: 10,
                captured_qpc: 101,
                active_mask: 1,
            },
        ),
        ApplyOutcome::Applied
    );
    let down = operation(&mut reducer);
    assert_eq!(down.direction, Direction::Down);
    complete(&mut reducer, down.id, true);

    assert_eq!(
        apply(
            &mut reducer,
            &Message::Activity {
                generation: 1,
                sequence: 4,
                connection_id: 20,
                captured_qpc: 101,
                active_mask: 1,
            },
        ),
        ApplyOutcome::Applied
    );
    assert_eq!(
        apply(
            &mut reducer,
            &Message::Retire {
                generation: 1,
                sequence: 5,
                connection_id: 10,
            },
        ),
        ApplyOutcome::Applied
    );
    assert_eq!(reducer.next_operation(), Ok(None));

    assert_eq!(
        apply(
            &mut reducer,
            &Message::Retire {
                generation: 1,
                sequence: 6,
                connection_id: 20,
            },
        ),
        ApplyOutcome::Applied
    );
    let up = operation(&mut reducer);
    assert_eq!(up.direction, Direction::Up);
    assert_eq!(up.key.id(), 0x57);
    complete(&mut reducer, up.id, true);
    assert!(!reducer.has_inserted_keys());
}

#[test]
fn successful_down_completed_after_revoke_becomes_cleanup_debt() {
    let mut reducer = DeliveryReducer::new(routes(&[(0, 0xe04b)]));
    activate(&mut reducer, 1);
    baseline(&mut reducer, 1, 1, 10);
    assert_eq!(
        apply(
            &mut reducer,
            &Message::Activity {
                generation: 1,
                sequence: 2,
                connection_id: 10,
                captured_qpc: 101,
                active_mask: 1,
            },
        ),
        ApplyOutcome::Applied
    );
    let down = operation(&mut reducer);

    assert_eq!(
        apply(&mut reducer, &Message::Revoke { generation: 1 }),
        ApplyOutcome::Applied
    );
    assert_eq!(
        apply(
            &mut reducer,
            &Message::Activity {
                generation: 1,
                sequence: 3,
                connection_id: 10,
                captured_qpc: 102,
                active_mask: 0,
            },
        ),
        ApplyOutcome::IgnoredStaleGeneration
    );
    complete(&mut reducer, down.id, true);
    assert!(reducer.has_inserted_keys());

    let cleanup = operation(&mut reducer);
    assert_eq!(cleanup.direction, Direction::Up);
    assert_eq!(cleanup.key.id(), 0xe04b);
    complete(&mut reducer, cleanup.id, true);
    assert!(!reducer.has_inserted_keys());
    activate(&mut reducer, 2);
}

#[test]
fn failed_release_keeps_ledger_debt_and_is_retried() {
    let mut reducer = DeliveryReducer::new(routes(&[(0, 0x48)]));
    activate(&mut reducer, 1);
    baseline(&mut reducer, 1, 1, 10);
    apply(
        &mut reducer,
        &Message::Activity {
            generation: 1,
            sequence: 2,
            connection_id: 10,
            captured_qpc: 101,
            active_mask: 1,
        },
    );
    let down = operation(&mut reducer);
    complete(&mut reducer, down.id, true);
    apply(
        &mut reducer,
        &Message::Activity {
            generation: 1,
            sequence: 3,
            connection_id: 10,
            captured_qpc: 102,
            active_mask: 0,
        },
    );

    let failed_up = operation(&mut reducer);
    assert_eq!(failed_up.direction, Direction::Up);
    complete(&mut reducer, failed_up.id, false);
    assert!(reducer.has_inserted_keys());
    let retry = operation(&mut reducer);
    assert_eq!(retry.direction, Direction::Up);
    assert_eq!(retry.key, failed_up.key);
    assert_ne!(retry.id, failed_up.id);
    complete(&mut reducer, retry.id, true);
    assert!(!reducer.has_inserted_keys());
}

#[test]
fn failed_release_does_not_starve_other_keys_or_allow_grant_before_cleanup() {
    let mut reducer = DeliveryReducer::new(routes(&[(0, 0x1c), (1, 0x30), (2, 0x31)]));
    activate(&mut reducer, 1);
    baseline(&mut reducer, 1, 1, 10);
    apply(
        &mut reducer,
        &Message::Activity {
            generation: 1,
            sequence: 2,
            connection_id: 10,
            captured_qpc: 101,
            active_mask: 0b111,
        },
    );
    for expected_key in [0x1c, 0x30, 0x31] {
        let down = operation(&mut reducer);
        assert_eq!(down.key.id(), expected_key);
        assert_eq!(down.direction, Direction::Down);
        complete(&mut reducer, down.id, true);
    }
    apply(
        &mut reducer,
        &Message::Activity {
            generation: 1,
            sequence: 3,
            connection_id: 10,
            captured_qpc: 102,
            active_mask: 0,
        },
    );

    let failed_a = operation(&mut reducer);
    assert_eq!(failed_a.key.id(), 0x1c);
    assert_eq!(failed_a.direction, Direction::Up);
    complete(&mut reducer, failed_a.id, false);
    assert_eq!(
        apply(&mut reducer, &Message::Revoke { generation: 1 }),
        ApplyOutcome::Applied
    );

    for expected_key in [0x30, 0x31] {
        let release = operation(&mut reducer);
        assert_eq!(release.key.id(), expected_key);
        assert_eq!(release.direction, Direction::Up);
        complete(&mut reducer, release.id, true);
    }
    assert!(reducer.has_inserted_keys());
    assert_eq!(
        reducer.apply(&Message::Grant { generation: 2 }),
        Err(DeliveryError::CleanupPending)
    );

    let retry_a = operation(&mut reducer);
    assert_eq!(retry_a.key.id(), 0x1c);
    complete(&mut reducer, retry_a.id, true);
    assert!(!reducer.has_inserted_keys());
    activate(&mut reducer, 2);
}

#[test]
fn zero_connection_retire_is_invalid_without_consuming_sequence() {
    let mut reducer = reducer_with_active_key();
    assert_eq!(
        reducer.apply(&Message::Retire {
            generation: 1,
            sequence: 3,
            connection_id: 0,
        }),
        Err(DeliveryError::InvalidMessage)
    );
    assert_eq!(
        reducer.apply(&Message::Retire {
            generation: 1,
            sequence: 3,
            connection_id: 11,
        }),
        Ok(ApplyOutcome::Applied)
    );
    assert_eq!(reducer.next_operation(), Ok(None));
    assert_eq!(
        reducer.apply(&Message::Retire {
            generation: 1,
            sequence: 3,
            connection_id: 0,
        }),
        Ok(ApplyOutcome::IgnoredStaleSequence)
    );
}

#[test]
fn zero_connection_touch_lost_is_invalid_without_consuming_sequence() {
    let mut reducer = reducer_with_active_key();
    assert_eq!(
        reducer.apply(&Message::TouchLost {
            generation: 1,
            sequence: 3,
            connection_id: 0,
        }),
        Err(DeliveryError::InvalidMessage)
    );
    assert_eq!(
        reducer.apply(&Message::Activity {
            generation: 1,
            sequence: 3,
            connection_id: 11,
            captured_qpc: 102,
            active_mask: 0,
        }),
        Ok(ApplyOutcome::Applied)
    );
    assert_eq!(reducer.next_operation(), Ok(None));
    assert_eq!(
        reducer.apply(&Message::TouchLost {
            generation: 1,
            sequence: 3,
            connection_id: 0,
        }),
        Ok(ApplyOutcome::IgnoredStaleSequence)
    );
}

#[test]
fn zero_connection_lifecycle_messages_keep_stale_generation_disposition() {
    let mut reducer = DeliveryReducer::new(routes(&[]));
    activate(&mut reducer, 1);
    assert_eq!(
        apply(&mut reducer, &Message::Revoke { generation: 1 }),
        ApplyOutcome::Applied
    );
    activate(&mut reducer, 2);
    assert_eq!(
        reducer.apply(&Message::Retire {
            generation: 1,
            sequence: 1,
            connection_id: 0,
        }),
        Ok(ApplyOutcome::IgnoredStaleGeneration)
    );
    assert_eq!(
        reducer.apply(&Message::TouchLost {
            generation: 1,
            sequence: 2,
            connection_id: 0,
        }),
        Ok(ApplyOutcome::IgnoredStaleGeneration)
    );
}

#[test]
fn baselines_and_global_sequences_gate_activity() {
    let mut reducer = DeliveryReducer::new(routes(&[(0, 0x1c)]));
    activate(&mut reducer, 4);
    assert_eq!(
        reducer.apply(&Message::Activity {
            generation: 4,
            sequence: 1,
            connection_id: 10,
            captured_qpc: 101,
            active_mask: 1,
        }),
        Err(DeliveryError::UnbaselinedConnection)
    );
    baseline(&mut reducer, 4, 1, 10);
    assert_eq!(
        apply(
            &mut reducer,
            &Message::Activity {
                generation: 4,
                sequence: 1,
                connection_id: 10,
                captured_qpc: 101,
                active_mask: 1,
            },
        ),
        ApplyOutcome::IgnoredStaleSequence
    );
    assert_eq!(reducer.next_operation(), Ok(None));
}

#[test]
fn reset_retires_its_generation_and_new_grants_wait_for_cleanup() {
    let mut reducer = DeliveryReducer::new(routes(&[(0, 0x1c)]));
    activate(&mut reducer, 1);
    baseline(&mut reducer, 1, 1, 10);
    apply(
        &mut reducer,
        &Message::Activity {
            generation: 1,
            sequence: 2,
            connection_id: 10,
            captured_qpc: 101,
            active_mask: 1,
        },
    );
    let down = operation(&mut reducer);
    complete(&mut reducer, down.id, true);
    apply(&mut reducer, &Message::Reset { generation: 1 });
    assert_eq!(reducer.generation(), None);
    assert_eq!(
        reducer.apply(&Message::Baseline {
            generation: 1,
            sequence: 3,
            connection_id: 10,
            captured_qpc: 102,
        }),
        Ok(ApplyOutcome::IgnoredStaleGeneration)
    );
    assert_eq!(
        reducer.apply(&Message::Grant { generation: 2 }),
        Err(DeliveryError::CleanupPending)
    );
    let up = operation(&mut reducer);
    complete(&mut reducer, up.id, true);
    activate(&mut reducer, 2);
    assert_eq!(
        reducer.apply(&Message::Reset { generation: 1 }),
        Ok(ApplyOutcome::IgnoredStaleGeneration)
    );
    assert_eq!(reducer.generation(), Some(2));
}

#[test]
fn equal_qpc_activity_samples_are_ordered_by_global_sequence() {
    let mut reducer = DeliveryReducer::new(routes(&[(0, 0x1c)]));
    activate(&mut reducer, 1);
    baseline(&mut reducer, 1, 1, 10);
    apply(
        &mut reducer,
        &Message::Activity {
            generation: 1,
            sequence: 2,
            connection_id: 10,
            captured_qpc: 101,
            active_mask: 1,
        },
    );
    let down = operation(&mut reducer);
    complete(&mut reducer, down.id, true);
    apply(
        &mut reducer,
        &Message::Activity {
            generation: 1,
            sequence: 3,
            connection_id: 10,
            captured_qpc: 101,
            active_mask: 0,
        },
    );
    let up = operation(&mut reducer);
    assert_eq!(up.direction, Direction::Up);
    assert_eq!(
        reducer.complete_operation(down.id, true),
        Err(CompletionError::WrongOperation)
    );
    assert!(reducer.has_inserted_keys());
    complete(&mut reducer, up.id, true);
    assert!(!reducer.has_inserted_keys());
}

#[test]
fn touch_invalidation_releases_clicks_but_keeps_shared_non_touch_owner() {
    let mut reducer =
        DeliveryReducer::new(routes(&[(0, 0x1c), (16, 0x1c), (17, 0x30), (18, 0x31)]));
    activate(&mut reducer, 1);
    baseline(&mut reducer, 1, 1, 10);
    apply(
        &mut reducer,
        &Message::Activity {
            generation: 1,
            sequence: 2,
            connection_id: 10,
            captured_qpc: 101,
            active_mask: 1 | (1 << 16) | (1 << 17) | (1 << 18),
        },
    );
    for expected_key in [0x1c, 0x30, 0x31] {
        let down = operation(&mut reducer);
        assert_eq!(down.direction, Direction::Down);
        assert_eq!(down.key.id(), expected_key);
        complete(&mut reducer, down.id, true);
    }

    assert_eq!(
        apply(
            &mut reducer,
            &Message::TouchLost {
                generation: 1,
                sequence: 3,
                connection_id: 10,
            },
        ),
        ApplyOutcome::Applied
    );
    for expected_key in [0x30, 0x31] {
        let up = operation(&mut reducer);
        assert_eq!(up.direction, Direction::Up);
        assert_eq!(up.key.id(), expected_key);
        complete(&mut reducer, up.id, true);
    }
    assert_eq!(reducer.next_operation(), Ok(None));
    assert!(reducer.has_inserted_keys());
}
