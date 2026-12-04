use super::super::native_delivery::RetryState;
use super::key;
use crate::windows::delivery::tests::configuration;
use inputnext_delivery::{
    Action, ApplyOutcome, DeliveryError, DeliveryReducer, Direction, HeldUpdate, Message,
    Observation, PendingAction, SessionConfiguration, Target,
};

fn key_id(target: Target) -> u16 {
    match target {
        Target::Key(key) => key.id(),
        Target::Mouse(_) => panic!("expected a keyboard target"),
    }
}

fn three_key_configuration() -> SessionConfiguration {
    let actions = [
        Action::Held(Target::Key(key(0x1c))),
        Action::Held(Target::Key(key(0x30))),
        Action::Held(Target::Key(key(0x31))),
    ];
    configuration(
        &[&[actions[0]], &[actions[1]], &[actions[2]]],
        &[],
        false,
        false,
        false,
    )
}

fn reducer_with_three_inserted_keys(held_mask: u64) -> DeliveryReducer {
    let mut reducer = DeliveryReducer::new(three_key_configuration());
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
    submit_held(&mut reducer, 2, 0b111, 101);
    for expected in [0x1c, 0x30, 0x31] {
        let operation = next_held(&mut reducer);
        assert_eq!(operation.operation.direction, Direction::Down);
        assert_eq!(key_id(operation.operation.target), expected);
        assert_eq!(reducer.complete_action(operation.id, true), Ok(()));
    }
    submit_held(&mut reducer, 3, held_mask, 102);
    reducer
}

fn submit_held(reducer: &mut DeliveryReducer, sequence: u64, held_mask: u64, qpc: u64) {
    assert_eq!(
        reducer.apply(&Message::Observation(Observation {
            generation: 1,
            sequence,
            connection_id: 11,
            captured_qpc: qpc,
            held: HeldUpdate::Replace(held_mask),
            wheel_edges: 0,
            gesture: None,
        })),
        Ok(ApplyOutcome::Applied)
    );
}

fn next_held(reducer: &mut DeliveryReducer) -> inputnext_delivery::PendingOperation {
    match reducer.next_action() {
        Ok(Some(PendingAction::Held(operation))) => operation,
        Ok(Some(PendingAction::Wheel(_))) => panic!("expected a held operation"),
        Ok(None) => panic!("expected a pending operation"),
        Err(error) => panic!("operation selection failed: {error:?}"),
    }
}

#[test]
fn failed_release_pass_delays_without_admitting_the_repeated_key() {
    let mut reducer = reducer_with_three_inserted_keys(0b101);
    let mut retry = RetryState::default();

    let failed_release = next_held(&mut reducer);
    assert_eq!(key_id(failed_release.operation.target), 0x30);
    assert_eq!(failed_release.operation.direction, Direction::Up);
    assert_eq!(reducer.complete_action(failed_release.id, false), Ok(()));
    assert_eq!(
        reducer.apply(&Message::Revoke { generation: 1 }),
        Ok(ApplyOutcome::Applied)
    );
    retry.failed_release(failed_release.operation.target);

    // Revocation makes both held keys due, including the one across the cursor wrap.
    for expected in [0x1c, 0x31] {
        assert!(!retry.should_wait(10, &reducer));
        let operation = next_held(&mut reducer);
        assert_eq!(operation.operation.direction, Direction::Up);
        assert_eq!(key_id(operation.operation.target), expected);
        assert_eq!(reducer.complete_action(operation.id, true), Ok(()));
    }

    assert!(retry.should_wait(10, &reducer));
    assert_eq!(retry.deadline_ms(), Some(14));
    assert!(retry.should_wait(13, &reducer));
    assert_eq!(
        reducer.next_release_target(),
        Some(failed_release.operation.target)
    );
    assert_eq!(
        reducer.apply(&Message::Grant { generation: 2 }),
        Err(DeliveryError::CleanupPending)
    );
    assert!(reducer.has_inserted_targets());
    assert_eq!(reducer.generation(), None);

    assert!(!retry.should_wait(14, &reducer));
    let recovered = next_held(&mut reducer);
    assert_eq!(recovered.id.get(), failed_release.id.get() + 3);
    assert_eq!(recovered.operation.target, failed_release.operation.target);
    assert_eq!(reducer.complete_action(recovered.id, true), Ok(()));
    assert!(!reducer.has_inserted_targets());
    retry.clear();
    assert_eq!(
        reducer.apply(&Message::Grant { generation: 2 }),
        Ok(ApplyOutcome::Applied)
    );
}

#[test]
fn failed_down_with_cleanup_debt_is_prompt_but_without_debt_backs_off() {
    let reducer = DeliveryReducer::new(configuration(&[], &[], false, false, false));
    let mut retry = RetryState::default();
    retry.failed_new_input(true, 100);
    assert!(!retry.should_wait(100, &reducer));
    assert_eq!(retry.deadline_ms(), None);

    retry.failed_new_input(false, 100);
    assert!(retry.should_wait(100, &reducer));
    assert_eq!(retry.deadline_ms(), Some(104));
    assert!(retry.should_wait(103, &reducer));
    assert!(!retry.should_wait(104, &reducer));
}

#[test]
fn failed_down_revoke_makes_existing_inserted_keys_release_promptly() {
    let first = Action::Held(Target::Key(key(0x1c)));
    let second = Action::Held(Target::Key(key(0x30)));
    let mut reducer = DeliveryReducer::new(configuration(
        &[&[first], &[second]],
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
    submit_held(&mut reducer, 2, 0b01, 101);
    let first_down = next_held(&mut reducer);
    assert_eq!(key_id(first_down.operation.target), 0x1c);
    assert_eq!(reducer.complete_action(first_down.id, true), Ok(()));

    submit_held(&mut reducer, 3, 0b11, 102);
    let failed_down = next_held(&mut reducer);
    assert_eq!(failed_down.operation.direction, Direction::Down);
    assert_eq!(key_id(failed_down.operation.target), 0x30);
    assert_eq!(reducer.complete_action(failed_down.id, false), Ok(()));
    assert_eq!(
        reducer.apply(&Message::Revoke { generation: 1 }),
        Ok(ApplyOutcome::Applied)
    );

    let mut retry = RetryState::default();
    retry.failed_new_input(reducer.has_inserted_targets(), 200);
    assert!(!retry.should_wait(200, &reducer));
    let release = next_held(&mut reducer);
    assert_eq!(release.operation.direction, Direction::Up);
    assert_eq!(key_id(release.operation.target), 0x1c);
}

#[test]
fn failed_release_pass_backoff_is_bounded_and_increases() {
    let newest = key(0x31);
    let mut reducer = reducer_with_three_inserted_keys(0);
    let mut retry = RetryState::default();
    let mut now_ms = 1_000;
    let mut revoked = false;

    for delay in [4, 16, 64, 250, 250] {
        for _ in 0..3 {
            assert!(!retry.should_wait(now_ms, &reducer));
            let operation = next_held(&mut reducer);
            assert_eq!(operation.operation.direction, Direction::Up);
            assert_eq!(reducer.complete_action(operation.id, false), Ok(()));
            if !revoked {
                assert_eq!(
                    reducer.apply(&Message::Revoke { generation: 1 }),
                    Ok(ApplyOutcome::Applied)
                );
                revoked = true;
            }
            retry.failed_release(operation.operation.target);
        }
        assert!(retry.should_wait(now_ms, &reducer));
        let deadline = now_ms + delay;
        assert_eq!(retry.deadline_ms(), Some(deadline));
        assert!(retry.should_wait(deadline - 1, &reducer));
        assert!(!retry.should_wait(deadline, &reducer));
        now_ms = deadline + 1;
    }
    assert_eq!(reducer.next_release_target(), Some(Target::Key(newest)));
}
