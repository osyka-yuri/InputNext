use inputnext_delivery::{DeliveryReducer, Direction, Message, SkipReason, Target};

use super::{
    activate, apply, baseline, complete, configuration, drop_touch_message, key, mouse_button,
    operation, replace_message,
};

#[test]
fn local_mouse_denial_waits_for_neutral_without_revoking_keyboard_delivery() {
    let left = mouse_button(1);
    let mut reducer = DeliveryReducer::new(configuration(
        &[Target::Mouse(left), Target::Key(key(0x1c))],
        0,
        false,
    ));
    activate(&mut reducer, 1);
    baseline(&mut reducer, 1, 1, 10);
    apply(&mut reducer, &replace_message(1, 2, 10, 101, 1));

    let denied = operation(&mut reducer);
    assert_eq!(denied.target, Target::Mouse(left));
    assert_eq!(denied.direction, Direction::Down);
    assert_eq!(
        reducer.skip_action(denied.id, SkipReason::LocalDenial),
        Ok(())
    );
    assert_eq!(reducer.generation(), Some(1));
    assert!(!reducer.has_inserted_mouse());
    assert_eq!(reducer.next_action(), Ok(None));

    // Returning the pointer while the source remains held must not create a late mouse down.
    apply(&mut reducer, &replace_message(1, 3, 10, 102, 0b11));
    let key_down = operation(&mut reducer);
    assert_eq!(key_down.target, Target::Key(key(0x1c)));
    complete(&mut reducer, key_down.id, true);
    assert_eq!(reducer.next_action(), Ok(None));

    apply(&mut reducer, &replace_message(1, 4, 10, 103, 0b10));
    assert_eq!(reducer.next_action(), Ok(None));
    apply(&mut reducer, &replace_message(1, 5, 10, 104, 0b11));
    let fresh_down = operation(&mut reducer);
    assert_eq!(fresh_down.target, Target::Mouse(left));
    assert_eq!(fresh_down.direction, Direction::Down);
}

#[test]
fn held_poll_does_not_suppress_a_mouse_target_already_made_neutral() {
    let left = mouse_button(1);
    let mut reducer = DeliveryReducer::new(configuration(&[Target::Mouse(left)], 0, false));
    activate(&mut reducer, 1);
    baseline(&mut reducer, 1, 1, 10);
    apply(&mut reducer, &replace_message(1, 2, 10, 101, 1));
    let down = operation(&mut reducer);
    complete(&mut reducer, down.id, true);

    apply(&mut reducer, &replace_message(1, 3, 10, 102, 0));
    reducer.suppress_inserted_mouse();
    let up = operation(&mut reducer);
    assert_eq!(up.direction, Direction::Up);
    complete(&mut reducer, up.id, true);

    apply(&mut reducer, &replace_message(1, 4, 10, 103, 1));
    let fresh_down = operation(&mut reducer);
    assert_eq!(fresh_down.target, Target::Mouse(left));
    assert_eq!(fresh_down.direction, Direction::Down);
}

#[test]
fn drop_touch_preserves_another_mouse_owner_and_retire_releases_both_targets() {
    let left = mouse_button(1);
    let mut reducer = DeliveryReducer::new(configuration(
        &[
            Target::Key(key(0x1c)),
            Target::Mouse(left),
            Target::Mouse(left),
        ],
        0b100,
        false,
    ));
    activate(&mut reducer, 1);
    baseline(&mut reducer, 1, 1, 10);
    baseline(&mut reducer, 1, 2, 20);
    apply(&mut reducer, &replace_message(1, 3, 10, 101, 0b011));
    let key_down = operation(&mut reducer);
    assert_eq!(key_down.target, Target::Key(key(0x1c)));
    complete(&mut reducer, key_down.id, true);
    let mouse_down = operation(&mut reducer);
    assert_eq!(mouse_down.target, Target::Mouse(left));
    complete(&mut reducer, mouse_down.id, true);
    assert_eq!(reducer.next_action(), Ok(None));

    apply(&mut reducer, &replace_message(1, 4, 20, 102, 0b100));
    assert_eq!(reducer.next_action(), Ok(None));

    apply(&mut reducer, &drop_touch_message(1, 5, 20));
    assert_eq!(reducer.next_action(), Ok(None));
    assert!(reducer.has_inserted_mouse());
    assert_eq!(reducer.generation(), Some(1));

    apply(
        &mut reducer,
        &Message::Retire {
            generation: 1,
            sequence: 6,
            connection_id: 10,
        },
    );
    // Releases follow reverse successful insertion order: mouse Down followed key Down.
    let mouse_up = operation(&mut reducer);
    assert_eq!(mouse_up.target, Target::Mouse(left));
    assert_eq!(mouse_up.direction, Direction::Up);
    complete(&mut reducer, mouse_up.id, true);
    let key_up = operation(&mut reducer);
    assert_eq!(key_up.target, Target::Key(key(0x1c)));
    assert_eq!(key_up.direction, Direction::Up);
    complete(&mut reducer, key_up.id, true);
    assert!(!reducer.has_inserted_targets());
}
