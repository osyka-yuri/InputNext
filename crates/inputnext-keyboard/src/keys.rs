//! Closed physical scan-code catalogue accepted by the delivery protocol.

/// Number of independently routed controller sources.
pub const SOURCE_COUNT: usize = 19;

/// Number of accepted physical keyboard scan codes.
pub const KEY_COUNT: usize = 99;

const EXTENDED_SCAN_CODES: [u16; 14] = [
    0xe01c, 0xe01d, 0xe035, 0xe038, 0xe047, 0xe048, 0xe049, 0xe04b, 0xe04d, 0xe04f, 0xe050, 0xe051,
    0xe052, 0xe053,
];

/// A physical keyboard key expressed as a base or E0-prefixed scan code.
///
/// The private representation ensures values can only be constructed from the closed catalogue.
#[derive(Clone, Copy, Debug, Eq, Hash, Ord, PartialEq, PartialOrd)]
pub struct KeyCode(u16);

/// Error returned when a wire value is not in the physical-key catalogue.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct KeyCodeError {
    /// Rejected scan-code value.
    pub id: u16,
}

impl KeyCode {
    /// Constructs a key code from an accepted physical scan-code value.
    ///
    /// # Errors
    ///
    /// Returns [`KeyCodeError`] when `id` is not in the closed physical-key catalogue.
    pub const fn new(id: u16) -> Result<Self, KeyCodeError> {
        if is_catalogued(id) {
            Ok(Self(id))
        } else {
            Err(KeyCodeError { id })
        }
    }

    /// Returns the canonical wire value for this key.
    #[must_use]
    pub const fn id(self) -> u16 {
        self.0
    }

    /// Returns the dense index used by the bounded insertion ledger.
    #[must_use]
    pub const fn index(self) -> usize {
        match self.0 {
            0x01..=0x53 => self.0 as usize - 1,
            0x57 => 83,
            0x58 => 84,
            _ => extended_index(self.0),
        }
    }
}

/// Decodes a route field where zero means that a source has no keyboard destination.
///
/// # Errors
///
/// Returns [`KeyCodeError`] when a nonzero route value is not catalogued.
pub const fn decode_route(id: u16) -> Result<Option<KeyCode>, KeyCodeError> {
    if id == 0 {
        Ok(None)
    } else {
        match KeyCode::new(id) {
            Ok(key) => Ok(Some(key)),
            Err(error) => Err(error),
        }
    }
}

/// Checks whether an identifier names a supported physical scan code.
#[must_use]
pub const fn is_catalogued(id: u16) -> bool {
    matches!(id, 0x01..=0x53 | 0x57 | 0x58) || is_extended(id)
}

const fn is_extended(id: u16) -> bool {
    let mut index = 0;
    while index < EXTENDED_SCAN_CODES.len() {
        if EXTENDED_SCAN_CODES[index] == id {
            return true;
        }
        index += 1;
    }
    false
}

const fn extended_index(id: u16) -> usize {
    let mut index = 0;
    while index < EXTENDED_SCAN_CODES.len() {
        if EXTENDED_SCAN_CODES[index] == id {
            return 85 + index;
        }
        index += 1;
    }
    // `KeyCode`'s private field and checked constructor make this unreachable.
    0
}

#[cfg(test)]
mod tests {
    #![allow(
        clippy::expect_used,
        reason = "Catalogue constants are intentionally asserted in test fixtures."
    )]

    use super::{KEY_COUNT, KeyCode, decode_route, is_catalogued};

    #[test]
    fn catalogue_has_unique_dense_indices() {
        let mut seen = [false; KEY_COUNT];
        for id in 1..=0x58 {
            if let Ok(key) = KeyCode::new(id) {
                assert!(!seen[key.index()]);
                seen[key.index()] = true;
            }
        }
        for id in [
            0xe01c, 0xe01d, 0xe035, 0xe038, 0xe047, 0xe048, 0xe049, 0xe04b, 0xe04d, 0xe04f, 0xe050,
            0xe051, 0xe052, 0xe053,
        ] {
            let key = KeyCode::new(id).expect("catalogue entry");
            assert!(!seen[key.index()]);
            seen[key.index()] = true;
        }
        assert!(seen.into_iter().all(core::convert::identity));
        assert_eq!(KEY_COUNT, 99);
    }

    #[test]
    fn route_zero_is_none_and_invalid_values_are_rejected() {
        assert_eq!(decode_route(0), Ok(None));
        assert_eq!(
            decode_route(0xe04b).map(|key| key.map(KeyCode::id)),
            Ok(Some(0xe04b))
        );
        assert_eq!(decode_route(0xe0), Err(super::KeyCodeError { id: 0xe0 }));
        assert!(!is_catalogued(0x54));
        assert!(!is_catalogued(0x56));
    }
}
