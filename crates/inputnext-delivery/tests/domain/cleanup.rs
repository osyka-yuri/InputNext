use inputnext_delivery::{ApplyOutcome, DeliveryError, DeliveryReducer, Direction, Message};

use super::{
    activate, apply, baseline, complete, key_configuration, key_id, operation, replace_message,
};

#[test]
fn successful_down_completed_after_revoke_becomes_cleanup_debt() {
    let mut reducer = DeliveryReducer::new(key_configuration(&[0xe04b]));
    activate(&mut reducer, 1);
    baseline(&mut reducer, 1, 1, 10);
    assert_eq!(
        apply(&mut reducer, &replace_message(1, 2, 10, 101, 1),),
        ApplyOutcome::Applied
    );
    let down = operation(&mut reducer);

    assert_eq!(
        apply(&mut reducer, &Message::Revoke { generation: 1 }),
        ApplyOutcome::Applied
    );
    assert_eq!(
        apply(&mut reducer, &replace_message(1, 3, 10, 102, 0),),
        ApplyOutcome::IgnoredStaleGeneration
    );
    complete(&mut reducer, down.id, true);
    assert!(reducer.has_inserted_targets());

    let cleanup = operation(&mut reducer);
    assert_eq!(cleanup.direction, Direction::Up);
    assert_eq!(key_id(cleanup.target), 0xe04b);
    complete(&mut reducer, cleanup.id, true);
    assert!(!reducer.has_inserted_targets());
    activate(&mut reducer, 2);
}

#[test]
fn failed_release_keeps_ledger_debt_and_is_retried() {
    let mut reducer = DeliveryReducer::new(key_configuration(&[0x48]));
    activate(&mut reducer, 1);
    baseline(&mut reducer, 1, 1, 10);
    apply(&mut reducer, &replace_message(1, 2, 10, 101, 1));
    let down = operation(&mut reducer);
    complete(&mut reducer, down.id, true);
    apply(&mut reducer, &replace_message(1, 3, 10, 102, 0));

    let failed_up = operation(&mut reducer);
    assert_eq!(failed_up.direction, Direction::Up);
    complete(&mut reducer, failed_up.id, false);
    assert!(reducer.has_inserted_targets());
    let retry = operation(&mut reducer);
    assert_eq!(retry.direction, Direction::Up);
    assert_eq!(retry.target, failed_up.target);
    assert_ne!(retry.id, failed_up.id);
    complete(&mut reducer, retry.id, true);
    assert!(!reducer.has_inserted_targets());
}

#[test]
fn failed_release_does_not_starve_other_keys_or_allow_grant_before_cleanup() {
    let mut reducer = DeliveryReducer::new(key_configuration(&[0x1c, 0x30, 0x31]));
    activate(&mut reducer, 1);
    baseline(&mut reducer, 1, 1, 10);
    apply(&mut reducer, &replace_message(1, 2, 10, 101, 0b111));
    for expected_key in [0x1c, 0x30, 0x31] {
        let down = operation(&mut reducer);
        assert_eq!(key_id(down.target), expected_key);
        assert_eq!(down.direction, Direction::Down);
        complete(&mut reducer, down.id, true);
    }
    apply(&mut reducer, &replace_message(1, 3, 10, 102, 0));

    let failed_c = operation(&mut reducer);
    assert_eq!(key_id(failed_c.target), 0x31);
    assert_eq!(failed_c.direction, Direction::Up);
    complete(&mut reducer, failed_c.id, false);
    assert_eq!(
        apply(&mut reducer, &Message::Revoke { generation: 1 }),
        ApplyOutcome::Applied
    );

    // Release order follows the reverse of successful native Down insertion order.
    for expected_key in [0x30, 0x1c] {
        let release = operation(&mut reducer);
        assert_eq!(key_id(release.target), expected_key);
        assert_eq!(release.direction, Direction::Up);
        complete(&mut reducer, release.id, true);
    }
    assert!(reducer.has_inserted_targets());
    assert_eq!(
        reducer.apply(&Message::Grant { generation: 2 }),
        Err(DeliveryError::CleanupPending)
    );

    let retry_c = operation(&mut reducer);
    assert_eq!(key_id(retry_c.target), 0x31);
    complete(&mut reducer, retry_c.id, true);
    assert!(!reducer.has_inserted_targets());
    activate(&mut reducer, 2);
}

#[test]
fn reset_retires_its_generation_and_new_grants_wait_for_cleanup() {
    let mut reducer = DeliveryReducer::new(key_configuration(&[0x1c]));
    activate(&mut reducer, 1);
    baseline(&mut reducer, 1, 1, 10);
    apply(&mut reducer, &replace_message(1, 2, 10, 101, 1));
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
