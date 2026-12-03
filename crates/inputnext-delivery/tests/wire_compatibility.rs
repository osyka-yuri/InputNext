#![allow(
    clippy::expect_used,
    reason = "A malformed shared fixture must stop the test at the failing record."
)]

use inputnext_delivery::wire::{
    REASON_ABANDONED_MUTEX, REASON_BOOTSTRAP, REASON_BUSY, REASON_DELIVERY, REASON_PROTOCOL,
};
use inputnext_delivery::{
    Action, Binding, BindingKind, Handshake, HandshakeKind, KeyCode, MAX_FRAME_SIZE, Message,
    SessionConfiguration, Target, WireError, decode_frame, decode_handshake, encode_frame,
    encode_handshake, keys::is_catalogued,
};
use std::vec::Vec;

const WIRE_VECTORS: &str = include_str!("../../../tests/support/system_input/wire_vectors.inc");
const SCAN_CODES: &str = include_str!("../../../tests/support/keyboard/scan_codes.inc");

fn vectors() -> impl Iterator<Item = (&'static str, bool, Vec<u8>)> {
    WIRE_VECTORS.lines().map(|line| {
        let record = line
            .strip_prefix('"')
            .and_then(|line| line.strip_suffix("\\n\""))
            .expect("fixture string literal");
        let mut fields = record.split_ascii_whitespace();
        let name = fields.next().expect("fixture name");
        let acceptance = fields.next().expect("fixture acceptance sign");
        let hex = fields.next().expect("fixture bytes");
        assert_eq!(fields.next(), None, "{name}");
        assert_eq!(hex.len() % 2, 0, "{name}");
        let bytes = (0..hex.len())
            .step_by(2)
            .map(|index| u8::from_str_radix(&hex[index..index + 2], 16).expect("fixture hex byte"))
            .collect();
        (name, acceptance == "+", bytes)
    })
}

fn is_handshake(frame: &[u8]) -> bool {
    matches!(u16::from_le_bytes([frame[6], frame[7]]), 1 | 2)
}

#[test]
fn wire_matches_shared_cpp_vectors() {
    let mut valid = 0;
    let mut invalid = 0;
    let mut output = [0; MAX_FRAME_SIZE];
    for (name, accepted, bytes) in vectors() {
        if accepted {
            valid += 1;
            if is_handshake(&bytes) {
                let handshake = decode_handshake(&bytes)
                    .unwrap_or_else(|error| panic!("valid handshake {name}: {error:?}"));
                let size = encode_handshake(&handshake, &mut output)
                    .unwrap_or_else(|error| panic!("encode handshake {name}: {error:?}"));
                assert_eq!(&output[..size], bytes, "{name}");
            } else {
                let message = decode_frame(&bytes)
                    .unwrap_or_else(|error| panic!("valid runtime frame {name}: {error:?}"));
                let size = encode_frame(&message, &mut output)
                    .unwrap_or_else(|error| panic!("encode runtime {name}: {error:?}"));
                assert_eq!(&output[..size], bytes, "{name}");
            }
        } else {
            invalid += 1;
            let result = if is_handshake(&bytes) {
                decode_handshake(&bytes).map(|_| ())
            } else {
                decode_frame(&bytes).map(|_| ())
            };
            assert!(result.is_err(), "malformed fixture accepted: {name}");
        }
    }
    assert_eq!(valid, 31);
    assert_eq!(invalid, 37);
}

#[test]
fn error_encoder_accepts_only_defined_reasons() {
    let mut output = [0; MAX_FRAME_SIZE];
    for reason in [
        REASON_BOOTSTRAP,
        REASON_BUSY,
        REASON_ABANDONED_MUTEX,
        REASON_PROTOCOL,
        REASON_DELIVERY,
    ] {
        assert!(
            encode_frame(
                &Message::Error {
                    reason,
                    native_error: 0,
                },
                &mut output,
            )
            .is_ok()
        );
    }
    for reason in [0, 6, u32::MAX] {
        assert_eq!(
            encode_frame(
                &Message::Error {
                    reason,
                    native_error: 0,
                },
                &mut output,
            ),
            Err(WireError::InvalidField { field: "reason" }),
        );
    }
}

#[test]
fn scan_codes_match_shared_cpp_catalogue() {
    let accepted: Vec<_> = SCAN_CODES
        .split(',')
        .map(str::trim)
        .filter(|token| !token.is_empty())
        .map(|token| {
            u16::from_str_radix(
                token
                    .strip_prefix("0x")
                    .expect("fixture scan code hex prefix"),
                16,
            )
            .expect("fixture scan code")
        })
        .collect();
    assert_eq!(accepted.len(), 99);
    assert!(accepted.is_sorted());

    let bindings = [Binding {
        kind: BindingKind::Physical,
        touch_dependent: false,
        first: 0,
        count: 1,
    }];
    let actions = [Action::Held(Target::Key(
        KeyCode::new(1).expect("catalogued key"),
    ))];
    let configuration =
        SessionConfiguration::new(&bindings, &actions, false, false, false).expect("catalogue");
    let handshake = Handshake {
        kind: HandshakeKind::Hello,
        nonce: [0; 16],
        configuration,
    };
    let mut frame = [0; MAX_FRAME_SIZE];
    let size = encode_handshake(&handshake, &mut frame).expect("encode handshake");

    for id in u16::MIN..=u16::MAX {
        let expected = accepted.binary_search(&id).is_ok();
        assert_eq!(is_catalogued(id), expected, "{id:#06x}");
        frame[90..92].copy_from_slice(&id.to_le_bytes());
        match decode_handshake(&frame[..size]) {
            Ok(decoded) => {
                assert!(expected, "{id:#06x}");
                assert_eq!(
                    decoded.configuration.actions(0),
                    [Action::Held(Target::Key(
                        KeyCode::new(id).expect("catalogued key")
                    ))]
                );
            }
            Err(error) => assert!(!expected, "{id:#06x}: {error:?}"),
        }
    }
}
