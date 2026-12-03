use inputnext_delivery::{
    Action, ApplyOutcome, Binding, BindingKind, DeliveryReducer, HeldUpdate, KeyCode, Message,
    MouseButton, Observation, Operation, OperationId, PendingAction, SessionConfiguration, Target,
};

mod cleanup;
mod connections;
mod mouse;
mod pointer;

fn key(id: u16) -> KeyCode {
    match KeyCode::new(id) {
        Ok(key) => key,
        Err(error) => panic!("invalid fixture key: {}", error.id),
    }
}

fn key_id(target: Target) -> u16 {
    match target {
        Target::Key(key) => key.id(),
        Target::Mouse(_) => panic!("expected a keyboard target"),
    }
}

fn key_target(id: u16) -> Target {
    Target::Key(key(id))
}

fn mouse_button(id: u16) -> MouseButton {
    match MouseButton::from_id(id) {
        Some(button) => button,
        None => panic!("invalid fixture mouse button: {id}"),
    }
}

/// Builds physical rules in catalogue order; the observation mask uses these dense binding IDs.
fn configuration(
    targets: &[Target],
    touch_dependent: u64,
    pointer_enabled: bool,
) -> SessionConfiguration {
    let mut bindings = Vec::with_capacity(targets.len());
    let mut actions = Vec::with_capacity(targets.len());
    for (index, target) in targets.iter().copied().enumerate() {
        let first = u8::try_from(actions.len()).unwrap_or_else(|_| panic!("fixture is bounded"));
        bindings.push(Binding {
            kind: BindingKind::Physical,
            touch_dependent: touch_dependent & (1_u64 << index) != 0,
            first,
            count: 1,
        });
        actions.push(Action::Held(target));
    }
    SessionConfiguration::new(&bindings, &actions, pointer_enabled, false, false)
        .unwrap_or_else(|error| panic!("invalid fixture catalogue: {error:?}"))
}

fn key_configuration(keys: &[u16]) -> SessionConfiguration {
    let targets = keys.iter().copied().map(key_target).collect::<Vec<_>>();
    configuration(&targets, 0, false)
}

fn apply(reducer: &mut DeliveryReducer, message: &Message) -> ApplyOutcome {
    match reducer.apply(message) {
        Ok(outcome) => outcome,
        Err(error) => panic!("fixture message rejected: {error:?}"),
    }
}

fn operation(reducer: &mut DeliveryReducer) -> Operation {
    match reducer.next_action() {
        Ok(Some(PendingAction::Held(action))) => action.operation,
        Ok(Some(PendingAction::Wheel(_))) => panic!("expected a held target operation"),
        Ok(None) => panic!("expected a delivery operation"),
        Err(error) => panic!("action selection failed: {error:?}"),
    }
}

fn complete(reducer: &mut DeliveryReducer, id: OperationId, succeeded: bool) {
    if let Err(error) = reducer.complete_action(id, succeeded) {
        panic!("action completion failed: {error:?}");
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

fn replace_message(
    generation: u64,
    sequence: u64,
    connection_id: u64,
    captured_qpc: u64,
    binding_mask: u64,
) -> Message {
    Message::Observation(Observation {
        generation,
        sequence,
        connection_id,
        captured_qpc,
        held: HeldUpdate::Replace(binding_mask),
        wheel_edges: 0,
        gesture: None,
    })
}

fn drop_touch_message(generation: u64, sequence: u64, connection_id: u64) -> Message {
    Message::Observation(Observation {
        generation,
        sequence,
        connection_id,
        captured_qpc: 0,
        held: HeldUpdate::DropTouch,
        wheel_edges: 0,
        gesture: None,
    })
}
