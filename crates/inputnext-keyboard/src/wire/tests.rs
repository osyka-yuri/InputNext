#![allow(
    clippy::expect_used,
    reason = "Fixture encoding failures should stop the protocol test immediately."
)]

use super::{
    HEADER_SIZE, MAX_FRAME_SIZE, Message, WireError, decode_frame, encode_frame,
    payload_len_from_header,
};
use crate::keys::{KeyCode, SOURCE_COUNT};

#[test]
fn hello_golden_header_and_round_trip() {
    let mut routes = [None; SOURCE_COUNT];
    routes[0] = Some(KeyCode::new(0x1c).expect("valid key"));
    routes[18] = Some(KeyCode::new(0xe04b).expect("valid extended key"));
    let message = Message::Hello {
        nonce: [0x5a; 16],
        routes,
    };
    let mut frame = [0xa5; MAX_FRAME_SIZE];
    let length = encode_frame(&message, &mut frame).expect("encode");
    assert_eq!(length, HEADER_SIZE + 54);
    assert_eq!(&frame[..4], b"INKB");
    assert_eq!(&frame[4..8], &[1, 0, 1, 0]);
    assert_eq!(&frame[8..16], &[54, 0, 0, 0, 0, 0, 0, 0]);
    assert_eq!(&frame[16..32], &[0; 16]);
    assert_eq!(&frame[32..64], &[0; 32]);
    assert_eq!(&frame[64..80], &[0x5a; 16]);
    assert_eq!(&frame[80..82], &[0x1c, 0]);
    assert_eq!(&frame[80 + 18 * 2..82 + 18 * 2], &[0x4b, 0xe0]);
    assert_eq!(decode_frame(&frame[..length]), Ok(message));
}

#[test]
fn header_rejects_unknown_reserved_and_unbounded_lengths() {
    let mut frame = [0; MAX_FRAME_SIZE];
    let length = encode_frame(&Message::Close, &mut frame).expect("encode");
    assert_eq!(
        payload_len_from_header(frame[..HEADER_SIZE].try_into().expect("header")),
        Ok(0)
    );

    frame[32] = 1;
    assert_eq!(
        decode_frame(&frame[..length]),
        Err(WireError::NonZeroReserved)
    );
    frame[32] = 0;
    frame[6..8].copy_from_slice(&99_u16.to_le_bytes());
    assert_eq!(
        payload_len_from_header(frame[..HEADER_SIZE].try_into().expect("header")),
        Err(WireError::UnknownKind { kind: 99 })
    );
    frame[6..8].copy_from_slice(&12_u16.to_le_bytes());
    frame[8..12].copy_from_slice(&u32::MAX.to_le_bytes());
    assert!(matches!(
        payload_len_from_header(frame[..HEADER_SIZE].try_into().expect("header")),
        Err(WireError::FrameTooLarge { .. })
    ));
}

#[test]
fn rejects_noncanonical_fields_and_trailing_bytes() {
    let mut frame = [0; MAX_FRAME_SIZE];
    let length = encode_frame(&Message::Close, &mut frame).expect("encode");
    frame[16] = 1;
    assert_eq!(
        decode_frame(&frame[..length]),
        Err(WireError::InvalidField {
            field: "generation"
        })
    );
    frame[16] = 0;
    assert_eq!(
        decode_frame(&frame[..=length]),
        Err(WireError::FrameLengthMismatch {
            expected: HEADER_SIZE,
            actual: HEADER_SIZE + 1,
        })
    );
}

#[test]
fn rejects_unknown_key_and_invalid_baseline_mask() {
    let mut routes = [None; SOURCE_COUNT];
    routes[3] = Some(KeyCode::new(0xe01c).expect("valid extended key"));
    let mut frame = [0; MAX_FRAME_SIZE];
    let length = encode_frame(
        &Message::Hello {
            nonce: [0; 16],
            routes,
        },
        &mut frame,
    )
    .expect("encode");
    frame[HEADER_SIZE + 16 + 3 * 2..HEADER_SIZE + 16 + 4 * 2]
        .copy_from_slice(&0xe054_u16.to_le_bytes());
    assert_eq!(
        decode_frame(&frame[..length]),
        Err(WireError::InvalidKeyCode { id: 0xe054 })
    );

    let baseline = Message::Baseline {
        generation: 1,
        sequence: 1,
        connection_id: 1,
        captured_qpc: 1,
    };
    let length = encode_frame(&baseline, &mut frame).expect("encode");
    frame[HEADER_SIZE + 16] = 1;
    assert_eq!(
        decode_frame(&frame[..length]),
        Err(WireError::InvalidField {
            field: "baseline active mask",
        })
    );
}

#[test]
fn touch_lost_has_a_canonical_connection_only_payload() {
    let message = Message::TouchLost {
        generation: 9,
        sequence: 17,
        connection_id: 0x0102_0304_0506_0708,
    };
    let mut frame = [0; MAX_FRAME_SIZE];
    let Ok(length) = encode_frame(&message, &mut frame) else {
        panic!("touch invalidation should encode");
    };
    assert_eq!(length, HEADER_SIZE + 8);
    assert_eq!(&frame[6..8], &[13, 0]);
    assert_eq!(
        &frame[16..32],
        &[9, 0, 0, 0, 0, 0, 0, 0, 17, 0, 0, 0, 0, 0, 0, 0]
    );
    assert_eq!(
        &frame[HEADER_SIZE..length],
        &0x0102_0304_0506_0708_u64.to_le_bytes()
    );
    assert_eq!(decode_frame(&frame[..length]), Ok(message));
}
