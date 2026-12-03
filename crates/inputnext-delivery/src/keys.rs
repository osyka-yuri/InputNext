//! Closed physical scan-code catalogue accepted by the delivery protocol.

const CONTIGUOUS_BASE_COUNT: usize = 0x53;
const EXTENDED_START: usize = CONTIGUOUS_BASE_COUNT + 2;
const EXTENDED_SCAN_CODES: [u16; 14] = [
    0xe01c, 0xe01d, 0xe035, 0xe038, 0xe047, 0xe048, 0xe049, 0xe04b, 0xe04d, 0xe04f, 0xe050, 0xe051,
    0xe052, 0xe053,
];

/// Number of accepted physical keyboard scan codes.
pub const KEY_COUNT: usize = EXTENDED_START + EXTENDED_SCAN_CODES.len();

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
            0x57 => CONTIGUOUS_BASE_COUNT,
            0x58 => CONTIGUOUS_BASE_COUNT + 1,
            _ => extended_index(self.0),
        }
    }

    pub(crate) fn from_index(index: usize) -> Option<Self> {
        let id = if index < CONTIGUOUS_BASE_COUNT {
            u16::try_from(index + 1).ok()?
        } else {
            match index - CONTIGUOUS_BASE_COUNT {
                0 => 0x57,
                1 => 0x58,
                _ => *EXTENDED_SCAN_CODES.get(index - EXTENDED_START)?,
            }
        };
        Some(Self(id))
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
            return EXTENDED_START + index;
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

    use super::{KEY_COUNT, KeyCode, is_catalogued};

    #[test]
    fn catalogue_has_unique_dense_indices() {
        let mut seen = [false; KEY_COUNT];
        for id in 1..=0x58 {
            if let Ok(key) = KeyCode::new(id) {
                assert!(!seen[key.index()]);
                seen[key.index()] = true;
                assert_eq!(KeyCode::from_index(key.index()), Some(key));
            }
        }
        for id in [
            0xe01c, 0xe01d, 0xe035, 0xe038, 0xe047, 0xe048, 0xe049, 0xe04b, 0xe04d, 0xe04f, 0xe050,
            0xe051, 0xe052, 0xe053,
        ] {
            let key = KeyCode::new(id).expect("catalogue entry");
            assert!(!seen[key.index()]);
            seen[key.index()] = true;
            assert_eq!(KeyCode::from_index(key.index()), Some(key));
        }
        assert!(seen.into_iter().all(core::convert::identity));
        assert_eq!(KEY_COUNT, 99);
        assert_eq!(KeyCode::from_index(KEY_COUNT), None);
    }

    #[test]
    fn uncatalogued_values_are_rejected() {
        assert_eq!(KeyCode::new(0), Err(super::KeyCodeError { id: 0 }));
        assert_eq!(KeyCode::new(0xe0), Err(super::KeyCodeError { id: 0xe0 }));
        assert!(!is_catalogued(0x54));
        assert!(!is_catalogued(0x56));
    }
}
