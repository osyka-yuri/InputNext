#![allow(
    clippy::expect_used,
    clippy::unwrap_used,
    clippy::cast_possible_truncation,
    reason = "Test helpers are bounded by checked fixture catalogues."
)]

mod action_ownership;
mod indexed_gestures;
mod recovery;
mod tap_drag;

use super::{ApplyOutcome, DeliveryError, DeliveryReducer, PendingAction};
use crate::KeyCode;
use crate::targets::{Action, MouseButton, Target};
use crate::wire::{
    Binding, BindingKind, Gesture, HeldUpdate, Message, Observation, SessionConfiguration,
};
use std::vec::Vec;

fn key(id: u16) -> Target {
    Target::Key(KeyCode::new(id).expect("test key"))
}

fn lmb() -> Target {
    Target::Mouse(MouseButton::from_id(1).expect("LMB"))
}

fn config(
    physical: &[(&[Action], bool)],
    gestures: &[(BindingKind, &[Action])],
    pointer: bool,
    drag: bool,
) -> SessionConfiguration {
    config_with_options(physical, gestures, pointer, false, drag)
}

fn config_with_options(
    physical: &[(&[Action], bool)],
    gestures: &[(BindingKind, &[Action])],
    pointer: bool,
    scroll: bool,
    drag: bool,
) -> SessionConfiguration {
    let mut bindings = Vec::new();
    let mut actions = Vec::new();
    for (items, touch) in physical {
        bindings.push(Binding {
            kind: BindingKind::Physical,
            touch_dependent: *touch,
            first: actions.len() as u8,
            count: items.len() as u8,
        });
        actions.extend_from_slice(items);
    }
    let mut gestures = gestures.to_vec();
    gestures.sort_by_key(|(kind, _)| kind.id());
    for (kind, items) in gestures {
        bindings.push(Binding {
            kind,
            touch_dependent: false,
            first: actions.len() as u8,
            count: items.len() as u8,
        });
        actions.extend_from_slice(items);
    }
    SessionConfiguration::new(&bindings, &actions, pointer, scroll, drag)
        .expect("canonical test catalogue")
}

fn start(reducer: &mut DeliveryReducer, generation: u64) {
    assert_eq!(
        reducer.apply(&Message::Grant { generation }),
        Ok(ApplyOutcome::Applied)
    );
    assert_eq!(
        reducer.apply(&Message::Baseline {
            generation,
            sequence: 1,
            connection_id: 11,
            captured_qpc: 100
        }),
        Ok(ApplyOutcome::Applied)
    );
}

fn observe(
    reducer: &mut DeliveryReducer,
    generation: u64,
    sequence: u64,
    held: HeldUpdate,
    wheel_edges: u64,
    gesture: Option<Gesture>,
) -> Result<ApplyOutcome, DeliveryError> {
    reducer.apply(&Message::Observation(Observation {
        generation,
        sequence,
        connection_id: 11,
        captured_qpc: if held == HeldUpdate::DropTouch && gesture.is_none() {
            0
        } else {
            101 + sequence
        },
        held,
        wheel_edges,
        gesture,
    }))
}

fn held(action: PendingAction) -> super::PendingOperation {
    let PendingAction::Held(pending) = action else {
        panic!("expected held action")
    };
    pending
}
