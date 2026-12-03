//! Closed target catalogue shared by keyboard and mouse button delivery.

use crate::KeyCode;

/// Number of supported mouse buttons.
pub const MOUSE_BUTTON_COUNT: usize = 5;

/// One detent direction for a non-held mouse-wheel action.
#[derive(Clone, Copy, Debug, Eq, Hash, Ord, PartialEq, PartialOrd)]
pub enum WheelDirection {
    /// Vertical wheel away from the user.
    Up,
    /// Vertical wheel toward the user.
    Down,
    /// Horizontal wheel to the left.
    Left,
    /// Horizontal wheel to the right.
    Right,
}

impl WheelDirection {
    /// Decodes the stable wire identifier (1 up, 2 down, 3 left, 4 right).
    #[must_use]
    pub const fn from_id(id: u16) -> Option<Self> {
        match id {
            1 => Some(Self::Up),
            2 => Some(Self::Down),
            3 => Some(Self::Left),
            4 => Some(Self::Right),
            _ => None,
        }
    }

    /// Returns the stable wire identifier.
    #[must_use]
    pub const fn id(self) -> u16 {
        match self {
            Self::Up => 1,
            Self::Down => 2,
            Self::Left => 3,
            Self::Right => 4,
        }
    }
}

/// Maximum absolute scroll detents represented by a wire message.
pub const MAX_SCROLL_STEPS: i16 = 273;

/// Checks whether a scroll value is nonzero and within the supported detent bound.
#[must_use]
pub(crate) const fn valid_scroll_steps(steps: i16) -> bool {
    steps != 0 && steps >= -MAX_SCROLL_STEPS && steps <= MAX_SCROLL_STEPS
}

/// Axis for wheel detents.
#[derive(Clone, Copy, Debug, Eq, Hash, Ord, PartialEq, PartialOrd)]
pub enum WheelAxis {
    /// Vertical mouse wheel.
    Vertical,
    /// Horizontal mouse wheel.
    Horizontal,
}

/// One action in a rule's ordered action list.
///
/// Held actions participate in the shared ownership ledger. Wheel actions are one-shot events
/// and never enter that ledger.
#[derive(Clone, Copy, Debug, Eq, Hash, Ord, PartialEq, PartialOrd)]
pub enum Action {
    /// A key or mouse button that can be held.
    Held(Target),
    /// A one-shot wheel detent.
    Wheel(WheelDirection),
}

/// Lifecycle marker for an authorized tap-to-drag track.
#[derive(Clone, Copy, Debug, Eq, Hash, Ord, PartialEq, PartialOrd)]
pub enum DragPhase {
    /// Begins holding the configured left mouse button.
    Begin,
    /// Completes the hold after the last accepted drag delta.
    End,
    /// Cancels a track and invalidates queued contact motion.
    Cancel,
}

/// Number of keyboard and mouse-button targets in the bounded ownership ledger.
pub const TARGET_COUNT: usize = crate::KEY_COUNT + MOUSE_BUTTON_COUNT;

/// A supported physical mouse button.
#[derive(Clone, Copy, Debug, Eq, Hash, Ord, PartialEq, PartialOrd)]
pub struct MouseButton(u16);

impl MouseButton {
    /// Creates a mouse button from its stable wire identifier.
    #[must_use]
    pub const fn from_id(id: u16) -> Option<Self> {
        match id {
            1..=5 => Some(Self(id)),
            _ => None,
        }
    }

    /// Returns this button's stable wire identifier.
    #[must_use]
    pub const fn id(self) -> u16 {
        self.0
    }

    /// Returns the dense button index used by the insertion ledger.
    #[must_use]
    pub const fn index(self) -> usize {
        self.0 as usize - 1
    }
}

/// A supported keyboard key or mouse button.
#[derive(Clone, Copy, Debug, Eq, Hash, Ord, PartialEq, PartialOrd)]
pub enum Target {
    /// Physical keyboard scan-code target.
    Key(KeyCode),
    /// Physical mouse-button target.
    Mouse(MouseButton),
}

impl Target {
    /// Returns this target's dense index in the shared insertion ledger.
    #[must_use]
    pub const fn index(self) -> usize {
        match self {
            Self::Key(key) => key.index(),
            Self::Mouse(button) => crate::KEY_COUNT + button.index(),
        }
    }

    pub(crate) fn from_index(index: usize) -> Option<Self> {
        if index < crate::KEY_COUNT {
            KeyCode::from_index(index).map(Self::Key)
        } else {
            let id = u16::try_from(index - crate::KEY_COUNT + 1).ok()?;
            MouseButton::from_id(id).map(Self::Mouse)
        }
    }

    /// Returns whether this target is a mouse button.
    #[must_use]
    pub const fn is_mouse(self) -> bool {
        matches!(self, Self::Mouse(_))
    }

    /// Returns whether this target is the left mouse button.
    #[must_use]
    pub const fn is_left_mouse(self) -> bool {
        matches!(self, Self::Mouse(MouseButton(1)))
    }
}

#[cfg(test)]
mod tests {
    use super::{MOUSE_BUTTON_COUNT, MouseButton, TARGET_COUNT, Target};

    #[test]
    fn mouse_button_ids_are_closed_and_stable() {
        for id in 1..=5 {
            let Some(button) = MouseButton::from_id(id) else {
                panic!("valid mouse button");
            };
            assert_eq!(button.id(), id);
            assert_eq!(button.index(), usize::from(id - 1));
            let target = Target::Mouse(button);
            assert_eq!(Target::from_index(target.index()), Some(target));
        }
        assert_eq!(MouseButton::from_id(0), None);
        assert_eq!(MouseButton::from_id(6), None);
        assert_eq!(MOUSE_BUTTON_COUNT, 5);
        assert_eq!(TARGET_COUNT, crate::KEY_COUNT + 5);
        assert_eq!(Target::from_index(TARGET_COUNT), None);
    }

    #[test]
    fn mouse_targets_follow_the_keyboard_ledger() {
        let Some(button) = MouseButton::from_id(1) else {
            panic!("left mouse button");
        };
        assert_eq!(Target::Mouse(button).index(), crate::KEY_COUNT);
        assert!(Target::Mouse(button).is_mouse());
    }
}
