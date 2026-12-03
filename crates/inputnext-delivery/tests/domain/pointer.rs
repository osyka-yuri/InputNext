use inputnext_delivery::{ApplyOutcome, DeliveryReducer, Direction, Message, SkipReason, Target};

use super::{
    activate, apply, baseline, complete, configuration, drop_touch_message, mouse_button,
    operation, replace_message,
};

#[test]
fn first_pointer_ready_owner_wins_and_other_connections_cannot_move() {
    let mut reducer = DeliveryReducer::new(configuration(&[], 0, true));
    activate(&mut reducer, 1);
    baseline(&mut reducer, 1, 1, 10); // Ordinary controller baselines first.
    baseline(&mut reducer, 1, 2, 20); // Qualified pointer controller.
    assert_eq!(reducer.pointer_owner(), None);

    assert_eq!(
        apply(
            &mut reducer,
            &Message::PointerReady {
                generation: 1,
                sequence: 3,
                connection_id: 20,
                captured_qpc: 101,
            },
        ),
        ApplyOutcome::Applied
    );
    assert_eq!(reducer.pointer_owner(), Some(20));
    assert!(reducer.pointer_is_ready(20));
    assert_eq!(
        apply(
            &mut reducer,
            &Message::PointerReady {
                generation: 1,
                sequence: 4,
                connection_id: 20,
                captured_qpc: 102,
            },
        ),
        ApplyOutcome::Applied
    );
    assert_eq!(
        apply(
            &mut reducer,
            &Message::PointerReady {
                generation: 1,
                sequence: 5,
                connection_id: 10,
                captured_qpc: 103,
            },
        ),
        ApplyOutcome::IgnoredPointerOwner
    );
    assert_eq!(
        apply(
            &mut reducer,
            &Message::Move {
                generation: 1,
                sequence: 6,
                connection_id: 10,
                captured_qpc: 104,
                dx: 4,
                dy: -2,
                tap_token: 0,
            },
        ),
        ApplyOutcome::IgnoredPointerOwner
    );
    assert_eq!(
        apply(
            &mut reducer,
            &Message::Move {
                generation: 1,
                sequence: 7,
                connection_id: 20,
                captured_qpc: 105,
                dx: 4,
                dy: -2,
                tap_token: 0,
            },
        ),
        ApplyOutcome::Applied
    );
}

#[test]
fn drop_touch_releases_the_click_without_revoking_the_pointer() {
    let button = Target::Mouse(mouse_button(1));
    let mut reducer = DeliveryReducer::new(configuration(&[button], 1, true));
    activate(&mut reducer, 1);
    baseline(&mut reducer, 1, 1, 10);
    apply(
        &mut reducer,
        &Message::PointerReady {
            generation: 1,
            sequence: 2,
            connection_id: 10,
            captured_qpc: 101,
        },
    );
    apply(&mut reducer, &replace_message(1, 3, 10, 102, 1));
    let down = operation(&mut reducer);
    assert_eq!((down.target, down.direction), (button, Direction::Down));
    complete(&mut reducer, down.id, true);

    apply(&mut reducer, &drop_touch_message(1, 4, 10));
    let up = operation(&mut reducer);
    assert_eq!((up.target, up.direction), (button, Direction::Up));
    complete(&mut reducer, up.id, true);
    assert_eq!(
        reducer.apply(&Message::Move {
            generation: 1,
            sequence: 5,
            connection_id: 10,
            captured_qpc: 103,
            dx: 1,
            dy: 0,
            tap_token: 0,
        }),
        Ok(ApplyOutcome::Applied)
    );
}

#[test]
fn pointer_owner_waits_for_ready_and_releases_on_retire() {
    let mut reducer = DeliveryReducer::new(configuration(&[], 0, true));
    activate(&mut reducer, 1);
    baseline(&mut reducer, 1, 1, 10);
    baseline(&mut reducer, 1, 2, 20);
    apply(
        &mut reducer,
        &Message::PointerReady {
            generation: 1,
            sequence: 3,
            connection_id: 20,
            captured_qpc: 101,
        },
    );

    assert_eq!(
        apply(
            &mut reducer,
            &Message::PointerLost {
                generation: 1,
                sequence: 4,
                connection_id: 20,
            },
        ),
        ApplyOutcome::Applied
    );
    assert_eq!(reducer.pointer_owner(), Some(20));
    assert!(!reducer.pointer_is_ready(20));
    assert_eq!(
        apply(
            &mut reducer,
            &Message::Move {
                generation: 1,
                sequence: 5,
                connection_id: 20,
                captured_qpc: 106,
                dx: 1,
                dy: 0,
                tap_token: 0,
            },
        ),
        ApplyOutcome::IgnoredPointerOwner
    );
    assert_eq!(
        apply(
            &mut reducer,
            &Message::PointerReady {
                generation: 1,
                sequence: 6,
                connection_id: 20,
                captured_qpc: 107,
            },
        ),
        ApplyOutcome::Applied
    );
    assert!(reducer.pointer_is_ready(20));

    assert_eq!(
        apply(
            &mut reducer,
            &Message::Retire {
                generation: 1,
                sequence: 7,
                connection_id: 20,
            },
        ),
        ApplyOutcome::Applied
    );
    assert_eq!(reducer.pointer_owner(), None);
    assert_eq!(
        apply(
            &mut reducer,
            &Message::PointerReady {
                generation: 1,
                sequence: 8,
                connection_id: 10,
                captured_qpc: 108,
            },
        ),
        ApplyOutcome::Applied
    );
    assert!(reducer.pointer_is_ready(10));
}

#[test]
fn locally_suppressed_motion_resumes_after_ordered_mouse_neutral_without_pointer_ready() {
    let left = mouse_button(1);
    let right = mouse_button(2);
    let mut reducer = DeliveryReducer::new(configuration(
        &[Target::Mouse(left), Target::Mouse(right)],
        0,
        true,
    ));
    activate(&mut reducer, 1);
    baseline(&mut reducer, 1, 1, 10);
    apply(
        &mut reducer,
        &Message::PointerReady {
            generation: 1,
            sequence: 2,
            connection_id: 10,
            captured_qpc: 101,
        },
    );
    apply(&mut reducer, &replace_message(1, 3, 10, 102, 2));
    let rejected = operation(&mut reducer);
    assert_eq!(rejected.target, Target::Mouse(right));
    assert_eq!(
        reducer.skip_action(rejected.id, SkipReason::LocalDenial),
        Ok(())
    );
    apply(&mut reducer, &replace_message(1, 4, 10, 103, 3));
    let down = operation(&mut reducer);
    assert_eq!(down.target, Target::Mouse(left));
    complete(&mut reducer, down.id, true);
    reducer.suppress_inserted_mouse();

    assert!(reducer.pointer_is_ready(10));
    let suppressed_move = Message::Move {
        generation: 1,
        sequence: 5,
        connection_id: 10,
        captured_qpc: 104,
        dx: 2,
        dy: 0,
        tap_token: 0,
    };
    assert_eq!(
        apply(&mut reducer, &suppressed_move),
        ApplyOutcome::IgnoredInterruptedHold
    );
    assert_eq!(
        apply(&mut reducer, &suppressed_move),
        ApplyOutcome::IgnoredStaleSequence
    );

    let up = operation(&mut reducer);
    assert_eq!(up.direction, Direction::Up);
    complete(&mut reducer, up.id, true);
    apply(&mut reducer, &replace_message(1, 6, 10, 105, 2));
    assert_eq!(reducer.next_action(), Ok(None));

    assert_eq!(
        apply(
            &mut reducer,
            &Message::Move {
                generation: 1,
                sequence: 7,
                connection_id: 10,
                captured_qpc: 106,
                dx: 2,
                dy: 0,
                tap_token: 0,
            },
        ),
        ApplyOutcome::Applied
    );
}
