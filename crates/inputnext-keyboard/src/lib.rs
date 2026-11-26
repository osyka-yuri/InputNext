#![no_std]

//! Bounded, platform-independent protocol and key ownership logic for keyboard delivery.

pub mod delivery;
pub mod keys;
pub mod wire;

pub use delivery::{
    ApplyOutcome, CompletionError, DeliveryError, DeliveryReducer, Direction, Operation,
    OperationId, TOUCH_SOURCE_MASK,
};
pub use keys::{KEY_COUNT, KeyCode, KeyCodeError, SOURCE_COUNT};
pub use wire::{
    HEADER_SIZE, MAX_FRAME_SIZE, Message, WireError, decode_frame, encode_frame,
    payload_len_from_header,
};
