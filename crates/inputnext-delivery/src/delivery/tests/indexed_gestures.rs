use super::super::{ApplyOutcome, DeliveryReducer, Direction, PendingAction};
use super::{config, held, key, observe, start};
use crate::targets::Action;
use crate::wire::{BindingKind, Gesture, HeldUpdate};

#[test]
fn indexed_gesture_pulses_its_configured_catalogue_action() {
    let held_physical = [Action::Held(key(0x1e))];
    let pulse = [Action::Held(key(0x20))];
    let indexed = BindingKind::indexed_gesture(1).expect("second catalogue slot");
    let mut reducer = DeliveryReducer::new(config(
        &[(&held_physical, false)],
        &[(indexed, &pulse)],
        false,
        false,
    ));
    start(&mut reducer, 1);
    assert_eq!(
        reducer.apply(&crate::wire::Message::PointerReady {
            generation: 1,
            sequence: 2,
            connection_id: 11,
            captured_qpc: 101,
        }),
        Ok(ApplyOutcome::Applied)
    );

    assert_eq!(
        observe(
            &mut reducer,
            1,
            3,
            HeldUpdate::Unchanged,
            0,
            Some(Gesture {
                kind: indexed,
                tap_token: 0,
            }),
        ),
        Ok(ApplyOutcome::Applied)
    );
    let down = held(
        reducer
            .next_action()
            .expect("reducer is valid")
            .expect("pulse down"),
    );
    assert_eq!(down.operation.target, key(0x20));
    assert_eq!(down.operation.direction, Direction::Down);
    reducer
        .complete_action(down.id, true)
        .expect("complete pulse down");

    let PendingAction::Held(up) = reducer
        .next_action()
        .expect("reducer is valid")
        .expect("pulse release")
    else {
        panic!("gesture key pulse has a held release");
    };
    assert_eq!(up.operation.target, key(0x20));
    assert_eq!(up.operation.direction, Direction::Up);
    reducer
        .complete_action(up.id, true)
        .expect("complete pulse release");
    assert_eq!(reducer.next_action().expect("reducer is valid"), None);
}
