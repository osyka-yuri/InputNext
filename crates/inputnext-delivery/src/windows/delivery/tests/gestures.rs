use super::configuration;
use crate::windows::delivery::DeliveryWorker;
use inputnext_delivery::{
    Action, BindingKind, KeyCode, Message, MouseButton, SessionConfiguration, Target,
};

mod drag_admission;
mod drag_lifecycle;
mod taps;
mod wheel;

fn left_mouse() -> Target {
    match MouseButton::from_id(1) {
        Some(button) => Target::Mouse(button),
        None => panic!("left mouse button id must be valid"),
    }
}

fn test_key() -> Target {
    match KeyCode::new(0x1e) {
        Ok(key) => Target::Key(key),
        Err(error) => panic!("invalid test key: {}", error.id),
    }
}

fn tap_lmb_configuration(physical: &[&[Action]], drag: bool) -> SessionConfiguration {
    configuration(
        physical,
        &[(BindingKind::Tap, &[Action::Held(left_mouse())])],
        true,
        false,
        drag,
    )
}

fn register_pointer_owner(worker: &DeliveryWorker, qpc: u64) {
    assert!(worker.try_submit_frame(Message::Baseline {
        generation: 1,
        sequence: 1,
        connection_id: 1,
        captured_qpc: qpc,
    }));
    assert!(worker.try_submit_frame(Message::PointerReady {
        generation: 1,
        sequence: 2,
        connection_id: 1,
        captured_qpc: qpc,
    }));
}
