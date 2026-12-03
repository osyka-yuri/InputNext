use inputnext_delivery::{
    ApplyOutcome, CompletionError, DeliveryError, DeliveryReducer, Direction, Message,
};

use super::{
    activate, apply, baseline, complete, configuration, drop_touch_message, key_configuration,
    key_id, key_target, operation, replace_message,
};

fn reducer_with_active_key() -> DeliveryReducer {
    let mut reducer = DeliveryReducer::new(key_configuration(&[0x1c]));
    activate(&mut reducer, 1);
    baseline(&mut reducer, 1, 1, 11);
    assert_eq!(
        apply(&mut reducer, &replace_message(1, 2, 11, 101, 1),),
        ApplyOutcome::Applied
    );
    let down = operation(&mut reducer);
    complete(&mut reducer, down.id, true);
    reducer
}

#[test]
fn one_observation_transfers_same_target_between_bindings_without_an_edge() {
    let mut reducer = DeliveryReducer::new(key_configuration(&[0x1c, 0x1c]));
    activate(&mut reducer, 1);
    baseline(&mut reducer, 1, 1, 10);
    assert_eq!(
        apply(&mut reducer, &replace_message(1, 2, 10, 101, 1),),
        ApplyOutcome::Applied
    );

    let down = operation(&mut reducer);
    assert_eq!(down.direction, Direction::Down);
    assert_eq!(key_id(down.target), 0x1c);
    complete(&mut reducer, down.id, true);

    assert_eq!(
        apply(&mut reducer, &replace_message(1, 3, 10, 102, 2),),
        ApplyOutcome::Applied
    );
    assert_eq!(reducer.next_action(), Ok(None));
    assert!(reducer.has_inserted_targets());
}

#[test]
fn overlapping_connections_hold_until_the_last_binding_retires() {
    let mut reducer = DeliveryReducer::new(key_configuration(&[0x57]));
    activate(&mut reducer, 1);
    baseline(&mut reducer, 1, 1, 10);
    baseline(&mut reducer, 1, 2, 20);
    assert_eq!(
        apply(&mut reducer, &replace_message(1, 3, 10, 101, 1),),
        ApplyOutcome::Applied
    );
    let down = operation(&mut reducer);
    assert_eq!(down.direction, Direction::Down);
    complete(&mut reducer, down.id, true);

    assert_eq!(
        apply(&mut reducer, &replace_message(1, 4, 20, 101, 1),),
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
    assert_eq!(reducer.next_action(), Ok(None));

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
    assert_eq!(key_id(up.target), 0x57);
    complete(&mut reducer, up.id, true);
    assert!(!reducer.has_inserted_targets());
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
    let up = operation(&mut reducer);
    assert_eq!(up.direction, Direction::Up);
    complete(&mut reducer, up.id, true);
    assert_eq!(reducer.next_action(), Ok(None));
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
fn zero_connection_drop_touch_is_invalid_without_consuming_sequence() {
    let mut reducer = reducer_with_active_key();
    assert_eq!(
        reducer.apply(&drop_touch_message(1, 3, 0)),
        Err(DeliveryError::InvalidMessage)
    );
    assert_eq!(
        reducer.apply(&replace_message(1, 3, 11, 102, 0)),
        Ok(ApplyOutcome::Applied)
    );
    let up = operation(&mut reducer);
    assert_eq!(up.direction, Direction::Up);
    complete(&mut reducer, up.id, true);
    assert_eq!(reducer.next_action(), Ok(None));
    assert_eq!(
        reducer.apply(&drop_touch_message(1, 3, 0)),
        Ok(ApplyOutcome::IgnoredStaleSequence)
    );
}

#[test]
fn zero_connection_lifecycle_messages_keep_stale_generation_disposition() {
    let mut reducer = DeliveryReducer::new(key_configuration(&[]));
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
        reducer.apply(&drop_touch_message(1, 2, 0)),
        Ok(ApplyOutcome::IgnoredStaleGeneration)
    );
}

#[test]
fn baselines_and_global_sequences_gate_observations() {
    let mut reducer = DeliveryReducer::new(key_configuration(&[0x1c]));
    activate(&mut reducer, 4);
    assert_eq!(
        reducer.apply(&replace_message(4, 1, 10, 101, 1)),
        Err(DeliveryError::UnbaselinedConnection)
    );
    baseline(&mut reducer, 4, 1, 10);
    assert_eq!(
        apply(&mut reducer, &replace_message(4, 1, 10, 101, 1),),
        ApplyOutcome::IgnoredStaleSequence
    );
    assert_eq!(reducer.next_action(), Ok(None));
}

#[test]
fn equal_qpc_observations_are_ordered_by_global_sequence() {
    let mut reducer = DeliveryReducer::new(key_configuration(&[0x1c]));
    activate(&mut reducer, 1);
    baseline(&mut reducer, 1, 1, 10);
    apply(&mut reducer, &replace_message(1, 2, 10, 101, 1));
    let down = operation(&mut reducer);
    complete(&mut reducer, down.id, true);
    apply(&mut reducer, &replace_message(1, 3, 10, 101, 0));
    let up = operation(&mut reducer);
    assert_eq!(up.direction, Direction::Up);
    assert_eq!(
        reducer.complete_action(down.id, true),
        Err(CompletionError::WrongOperation)
    );
    assert!(reducer.has_inserted_targets());
    complete(&mut reducer, up.id, true);
    assert!(!reducer.has_inserted_targets());
}

#[test]
fn drop_touch_releases_touch_rules_but_keeps_shared_non_touch_owner() {
    let mut reducer = DeliveryReducer::new(configuration(
        &[
            key_target(0x1c),
            key_target(0x1c),
            key_target(0x30),
            key_target(0x31),
        ],
        0b1110,
        false,
    ));
    activate(&mut reducer, 1);
    baseline(&mut reducer, 1, 1, 10);
    apply(&mut reducer, &replace_message(1, 2, 10, 101, 0b1111));
    for expected_key in [0x1c, 0x30, 0x31] {
        let down = operation(&mut reducer);
        assert_eq!(down.direction, Direction::Down);
        assert_eq!(key_id(down.target), expected_key);
        complete(&mut reducer, down.id, true);
    }

    assert_eq!(
        apply(&mut reducer, &drop_touch_message(1, 3, 10),),
        ApplyOutcome::Applied
    );
    // Touch cleanup releases in reverse successful insertion order.
    for expected_key in [0x31, 0x30] {
        let up = operation(&mut reducer);
        assert_eq!(up.direction, Direction::Up);
        assert_eq!(key_id(up.target), expected_key);
        complete(&mut reducer, up.id, true);
    }
    assert_eq!(reducer.next_action(), Ok(None));
    assert!(reducer.has_inserted_targets());
}
