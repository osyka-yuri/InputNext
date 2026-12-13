#![no_std]

//! Bounded, platform-independent protocol and ownership logic for system-input delivery.

#[cfg(test)]
extern crate std;

pub mod delivery;
pub mod keys;
pub mod targets;
pub mod wire;

pub use delivery::{
    ApplyOutcome, CompletionError, DeliveryError, DeliveryReducer, Direction, Operation,
    OperationId, OperationSource, PendingAction, PendingOperation, PendingWheel, PointerState,
    SkipReason,
};
pub use keys::{KEY_COUNT, KeyCode, KeyCodeError};
pub use targets::{
    Action, DragPhase, MAX_SCROLL_STEPS, MOUSE_BUTTON_COUNT, MouseButton, TARGET_COUNT, Target,
    WheelAxis, WheelDirection,
};
pub use wire::{
    Binding, BindingKind, Gesture, HEADER_SIZE, Handshake, HandshakeKind, HeldUpdate,
    INDEXED_GESTURE_ID_BASE, INDEXED_GESTURE_ID_LAST, IndexedGestureIndex, MAX_ACTIONS,
    MAX_BINDINGS, MAX_FRAME_SIZE, Message, Observation, REASON_ABANDONED_MUTEX, REASON_BOOTSTRAP,
    REASON_BUSY, REASON_DELIVERY, REASON_PROTOCOL, SessionConfiguration, WireError, decode_frame,
    decode_handshake, encode_frame, encode_handshake, payload_len_from_header,
};
