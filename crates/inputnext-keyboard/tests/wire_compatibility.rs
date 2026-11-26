#![allow(
    clippy::expect_used,
    reason = "A malformed shared fixture must stop the test at the failing record."
)]

use inputnext_keyboard::keys::{decode_route, is_catalogued};
use inputnext_keyboard::wire::{
    REASON_ABANDONED_MUTEX, REASON_BOOTSTRAP, REASON_BUSY, REASON_DELIVERY, REASON_PROTOCOL,
};
use inputnext_keyboard::{KeyCode, MAX_FRAME_SIZE, Message, WireError, decode_frame, encode_frame};

const WIRE_VECTORS: &str = include_str!("../../../tests/support/keyboard/wire_vectors.inc");
const SCAN_CODES: &str = include_str!("../../../tests/support/keyboard/scan_codes.inc");

fn expected_messages() -> [Message; 18] {
    let generation = 0x0102_0304_0506_0708;
    let sequence = 0x1112_1314_1516_1718;
    let connection_id = 0x2122_2324_2526_2728;
    let captured_qpc = 0x3132_3334_3536_3738;
    let nonce = [
        0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee,
        0xff,
    ];
    let mut ready_nonce = nonce;
    ready_nonce.reverse();
    let routes = [
        0x001c, 0xe01c, 0x002a, 0xe01d, 0x0057, 0xe035, 0x0058, 0xe038, 0x0047, 0xe047, 0x0048,
        0xe048, 0x0049, 0xe049, 0x004b, 0xe04b, 0, 0xe052, 0xe053,
    ]
    .map(|id| decode_route(id).expect("fixture route"));

    [
        Message::Hello { nonce, routes },
        Message::Ready { nonce: ready_nonce },
        Message::Error {
            reason: REASON_BOOTSTRAP,
            native_error: 0xa1b2_c3d4,
        },
        Message::Error {
            reason: REASON_BUSY,
            native_error: 0,
        },
        Message::Error {
            reason: REASON_ABANDONED_MUTEX,
            native_error: 0,
        },
        Message::Error {
            // Wire v1 retains the retired reason value for compatibility with existing peers.
            reason: 4,
            native_error: 0,
        },
        Message::Error {
            reason: REASON_PROTOCOL,
            native_error: 0,
        },
        Message::Error {
            reason: REASON_DELIVERY,
            native_error: 0,
        },
        Message::Ping {
            challenge: sequence,
        },
        Message::Pong {
            challenge: sequence,
        },
        Message::Grant { generation },
        Message::Revoke { generation },
        Message::Baseline {
            generation,
            sequence,
            connection_id,
            captured_qpc,
        },
        Message::Activity {
            generation,
            sequence,
            connection_id,
            captured_qpc,
            active_mask: 0x5_1234,
        },
        Message::Retire {
            generation,
            sequence,
            connection_id,
        },
        Message::Reset { generation },
        Message::Close,
        Message::TouchLost {
            generation,
            sequence,
            connection_id,
        },
    ]
}

#[test]
fn wire_matches_shared_cpp_vectors() {
    let mut expected = expected_messages().into_iter();
    let mut output = [0; MAX_FRAME_SIZE];
    // The quotes and escaped newline let the C++ test include the same records as a literal.
    for line in WIRE_VECTORS.lines() {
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
        let bytes: Vec<_> = (0..hex.len())
            .step_by(2)
            .map(|index| u8::from_str_radix(&hex[index..index + 2], 16).expect("fixture hex byte"))
            .collect();

        let decoded = decode_frame(&bytes);
        if acceptance == "-" {
            assert!(decoded.is_err(), "{name}: {decoded:?}");
            continue;
        }
        assert_eq!(acceptance, "+", "{name}");
        let message = expected.next().expect("expected typed message");
        let size = encode_frame(&message, &mut output).expect("encode expected message");
        assert_eq!(&output[..size], bytes, "{name}");
        assert_eq!(decoded, Ok(message), "{name}");
    }
    assert_eq!(expected.next(), None);
}

#[test]
fn error_encoder_rejects_unknown_reasons() {
    let mut output = [0; MAX_FRAME_SIZE];
    for reason in [0, 7, u32::MAX] {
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

    let mut frame = [0; MAX_FRAME_SIZE];
    let size = encode_frame(
        &Message::Hello {
            nonce: [0; 16],
            routes: [None; inputnext_keyboard::SOURCE_COUNT],
        },
        &mut frame,
    )
    .expect("encode empty hello");
    for id in u16::MIN..=u16::MAX {
        let expected = accepted.binary_search(&id).is_ok();
        assert_eq!(is_catalogued(id), expected, "{id:#06x}");
        frame[80..82].copy_from_slice(&id.to_le_bytes());
        match decode_frame(&frame[..size]) {
            Ok(Message::Hello { routes, .. }) => {
                assert!(expected || id == 0, "{id:#06x}");
                assert_eq!(routes[0].map_or(0, KeyCode::id), id);
            }
            Err(error) => assert!(!expected && id != 0, "{id:#06x}: {error:?}"),
            Ok(other) => panic!("decoded wrong message: {other:?}"),
        }
    }
}
