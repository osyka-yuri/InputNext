//! Immutable bounded rule and action catalogue.

use super::{
    WireError,
    layout::{OPTION_DRAG, OPTION_POINTER, OPTION_SCROLL},
};
use crate::Action;

const INDEXED_GESTURE_CAPACITY: u8 = 64;
/// Maximum number of canonical rules in one session catalogue.
pub const MAX_BINDINGS: usize = INDEXED_GESTURE_CAPACITY as usize;
/// First stable wire identifier reserved for a gesture at its catalogue slot.
pub const INDEXED_GESTURE_ID_BASE: u8 = 0x80;
/// Last stable wire identifier reserved for a gesture at its catalogue slot.
pub const INDEXED_GESTURE_ID_LAST: u8 = INDEXED_GESTURE_ID_BASE + INDEXED_GESTURE_CAPACITY - 1;
/// Maximum number of ordered actions in one session catalogue.
pub const MAX_ACTIONS: usize = 255;

/// Valid zero-based slot encoded by an indexed gesture binding kind.
#[derive(Clone, Copy, Debug, Eq, Hash, Ord, PartialEq, PartialOrd)]
pub struct IndexedGestureIndex(u8);

impl IndexedGestureIndex {
    /// Constructs a catalogue slot that fits in the indexed gesture wire range.
    #[must_use]
    pub fn new(index: usize) -> Option<Self> {
        u8::try_from(index)
            .ok()
            .filter(|index| *index < INDEXED_GESTURE_CAPACITY)
            .map(Self)
    }

    /// Returns the zero-based catalogue slot.
    #[must_use]
    pub const fn get(self) -> usize {
        self.0 as usize
    }
}

/// Stable kind of a rule in the session catalogue.
#[derive(Clone, Copy, Debug, Eq, Hash, Ord, PartialEq, PartialOrd)]
pub enum BindingKind {
    /// Reserved absence value used only by observation payloads and fixed storage padding.
    None,
    /// A physical source or controller chord. Multiple physical rules share this kind; their
    /// catalogue order is the arbiter priority chosen by the host.
    Physical,
    /// A one-finger left swipe.
    SwipeLeft,
    /// A one-finger right swipe.
    SwipeRight,
    /// A one-finger upward swipe.
    SwipeUp,
    /// A one-finger downward swipe.
    SwipeDown,
    /// A one-finger tap.
    Tap,
    /// A two-finger tap.
    TwoFingerTap,
    /// An additional gesture pulse identified by its exact slot in the full binding catalogue.
    IndexedGesture(IndexedGestureIndex),
}

impl BindingKind {
    /// Decodes a stable binding kind, including the observation-only absence sentinel.
    #[must_use]
    pub const fn from_id(id: u8) -> Option<Self> {
        match id {
            0 => Some(Self::None),
            1 => Some(Self::Physical),
            2 => Some(Self::SwipeLeft),
            3 => Some(Self::SwipeRight),
            4 => Some(Self::SwipeUp),
            5 => Some(Self::SwipeDown),
            6 => Some(Self::Tap),
            7 => Some(Self::TwoFingerTap),
            INDEXED_GESTURE_ID_BASE..=INDEXED_GESTURE_ID_LAST => Some(Self::IndexedGesture(
                IndexedGestureIndex(id - INDEXED_GESTURE_ID_BASE),
            )),
            _ => None,
        }
    }

    /// Returns the stable wire identifier.
    #[must_use]
    pub const fn id(self) -> u8 {
        match self {
            Self::None => 0,
            Self::Physical => 1,
            Self::SwipeLeft => 2,
            Self::SwipeRight => 3,
            Self::SwipeUp => 4,
            Self::SwipeDown => 5,
            Self::Tap => 6,
            Self::TwoFingerTap => 7,
            Self::IndexedGesture(index) => INDEXED_GESTURE_ID_BASE + index.0,
        }
    }

    /// Creates the indexed pulse kind for a catalogue slot, if it is within capacity.
    #[must_use]
    pub fn indexed_gesture(index: usize) -> Option<Self> {
        IndexedGestureIndex::new(index).map(Self::IndexedGesture)
    }

    /// Returns whether this is a valid kind in the indexed gesture pulse range.
    #[must_use]
    pub const fn is_indexed_gesture(self) -> bool {
        matches!(self, Self::IndexedGesture(_))
    }

    /// Returns the catalogue slot encoded by this indexed gesture kind.
    #[must_use]
    pub fn indexed_gesture_index(self) -> Option<usize> {
        match self {
            Self::IndexedGesture(index) => Some(index.get()),
            _ => None,
        }
    }

    /// Returns whether this kind represents a touch gesture.
    #[must_use]
    pub const fn is_gesture(self) -> bool {
        matches!(
            self,
            Self::SwipeLeft
                | Self::SwipeRight
                | Self::SwipeUp
                | Self::SwipeDown
                | Self::Tap
                | Self::TwoFingerTap
        ) || self.is_indexed_gesture()
    }
}

/// One rule descriptor in the canonical session catalogue.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Binding {
    /// Rule kind. Physical rules occupy the prefix; gesture kinds follow in increasing order.
    pub kind: BindingKind,
    /// Whether this physical rule depends on touch input being present.
    pub touch_dependent: bool,
    /// First action index in the flattened catalogue.
    pub first: u8,
    /// Number of ordered actions in this rule. Every rule is nonempty.
    pub count: u8,
}

impl Binding {
    pub(super) const EMPTY: Self = Self {
        kind: BindingKind::None,
        touch_dependent: false,
        first: 0,
        count: 0,
    };
}

/// A recognized touch gesture observation.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Gesture {
    /// Kind of gesture reported by the host.
    pub kind: BindingKind,
    /// Nonzero token for a tap; zero for every other gesture.
    pub tap_token: u64,
}

/// Update operation for the complete set of active physical rules.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum HeldUpdate {
    /// Preserve held-rule state. This is only valid when another effect is present.
    Unchanged,
    /// Replace held-rule state with this complete catalogue-index mask.
    Replace(u64),
    /// Clear touch-dependent physical rules while preserving other held rules.
    DropTouch,
}

/// A single observation from one input connection.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Observation {
    /// Active delivery generation.
    pub generation: u64,
    /// Strictly increasing session sequence number.
    pub sequence: u64,
    /// Connection that produced this observation.
    pub connection_id: u64,
    /// Capture timestamp in the host QPC clock domain, or zero for a bare touch invalidation.
    pub captured_qpc: u64,
    /// Held-rule state update.
    pub held: HeldUpdate,
    /// One-shot wheel-only rule mask. Mixed held/wheel actions pulse on held activation instead.
    pub wheel_edges: u64,
    /// Optional completed touch gesture.
    pub gesture: Option<Gesture>,
}

/// Startup handshake frame. Handshake messages are never placed in the runtime message queue.
#[derive(Clone, Debug, Eq, PartialEq)]
pub struct Handshake {
    /// Whether this frame is the client's Hello or server's Ready response.
    pub kind: HandshakeKind,
    /// Per-session challenge nonce.
    pub nonce: [u8; 16],
    /// Immutable rules and action catalogue installed for the session.
    pub configuration: SessionConfiguration,
}

/// Kind of startup handshake frame.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum HandshakeKind {
    /// Client's initial catalogue announcement.
    Hello,
    /// Server's acknowledgement of the exact installed catalogue.
    Ready,
}

/// Immutable, bounded rules and action catalogue for one session.
/// Binding IDs are their indexes in the canonical catalogue. The host decides physical rule
/// priority before constructing this object; the companion consumes state bits and does not
/// arbitrate physical sources again.
#[derive(Clone, Debug, Eq, PartialEq)]
pub struct SessionConfiguration {
    bindings: [Binding; MAX_BINDINGS],
    binding_count: u8,
    actions: [Action; MAX_ACTIONS],
    action_count: u8,
    held_mask: u64,
    wheel_only_mask: u64,
    touch_mask: u64,
    options: u16,
    contacts_enabled: bool,
}

impl SessionConfiguration {
    /// Creates a canonical immutable catalogue from a rule list and its flattened actions.
    ///
    /// Physical rules must form a prefix. Gesture rules must follow in strictly increasing
    /// gesture-kind order. Action spans must be contiguous and cover the complete action list.
    ///
    /// # Errors
    ///
    /// Returns [`WireError`] when the catalogue is not canonical or exceeds its independent
    /// binding/action capacity.
    pub fn new(
        bindings: &[Binding],
        actions: &[Action],
        pointer_enabled: bool,
        scroll_enabled: bool,
        drag_enabled: bool,
    ) -> Result<Self, WireError> {
        if bindings.len() > MAX_BINDINGS || actions.len() > MAX_ACTIONS {
            return Err(WireError::InvalidField {
                field: "catalogue capacity",
            });
        }
        let features = inspect_bindings(bindings, actions)?;
        if drag_enabled && (!pointer_enabled || !features.tap_has_left_mouse) {
            return Err(WireError::InvalidField {
                field: "drag_enabled",
            });
        }
        let options = (u16::from(pointer_enabled) * OPTION_POINTER)
            | (u16::from(scroll_enabled) * OPTION_SCROLL)
            | (u16::from(drag_enabled) * OPTION_DRAG);
        let contacts_enabled = pointer_enabled || scroll_enabled || features.has_gestures;

        let mut stored_bindings = [Binding::EMPTY; MAX_BINDINGS];
        stored_bindings[..bindings.len()].copy_from_slice(bindings);
        let mut stored_actions = [Action::Wheel(crate::WheelDirection::Up); MAX_ACTIONS];
        stored_actions[..actions.len()].copy_from_slice(actions);
        Ok(Self {
            bindings: stored_bindings,
            binding_count: u8::try_from(bindings.len()).map_err(|_| WireError::InvalidField {
                field: "catalogue capacity",
            })?,
            actions: stored_actions,
            action_count: u8::try_from(actions.len()).map_err(|_| WireError::InvalidField {
                field: "catalogue capacity",
            })?,
            held_mask: features.held_mask,
            wheel_only_mask: features.wheel_only_mask,
            touch_mask: features.touch_mask,
            options,
            contacts_enabled,
        })
    }

    /// Returns the configured canonical binding descriptors.
    #[must_use]
    pub fn bindings(&self) -> &[Binding] {
        &self.bindings[..usize::from(self.binding_count)]
    }

    /// Returns the ordered actions for one binding ID, or an empty slice for an invalid ID.
    #[must_use]
    pub fn actions(&self, binding_id: u8) -> &[Action] {
        let Some(binding) = self.bindings().get(usize::from(binding_id)) else {
            return &[];
        };
        let first = usize::from(binding.first);
        &self.actions[first..first + usize::from(binding.count)]
    }

    pub(super) fn all_actions(&self) -> &[Action] {
        &self.actions[..usize::from(self.action_count)]
    }

    pub(super) const fn wire_options(&self) -> u16 {
        self.options
    }

    /// Returns the catalogue ID of a gesture rule, if configured.
    #[must_use]
    pub fn gesture_binding(&self, kind: BindingKind) -> Option<u8> {
        if !kind.is_gesture() {
            return None;
        }
        if let Some(index) = kind.indexed_gesture_index() {
            return self
                .bindings()
                .get(index)
                .filter(|binding| binding.kind == kind)
                .and_then(|_| u8::try_from(index).ok());
        }
        self.bindings()
            .iter()
            .rposition(|binding| binding.kind == kind)
            .and_then(|index| u8::try_from(index).ok())
    }

    /// Returns physical-rule bits whose action list contains a held target.
    #[must_use]
    pub const fn held_mask(&self) -> u64 {
        self.held_mask
    }

    /// Returns physical-rule bits whose actions contain only wheel operations.
    #[must_use]
    pub const fn wheel_only_mask(&self) -> u64 {
        self.wheel_only_mask
    }

    /// Returns physical rule bits that depend on touch input.
    #[must_use]
    pub const fn touch_mask(&self) -> u64 {
        self.touch_mask
    }

    /// Returns whether pointer movement is enabled.
    #[must_use]
    pub const fn pointer_enabled(&self) -> bool {
        self.options & OPTION_POINTER != 0
    }

    /// Returns whether touchpad scroll input is enabled.
    #[must_use]
    pub const fn scroll_enabled(&self) -> bool {
        self.options & OPTION_SCROLL != 0
    }

    /// Returns whether tap-authorized dragging is enabled.
    #[must_use]
    pub const fn drag_enabled(&self) -> bool {
        self.options & OPTION_DRAG != 0
    }

    /// Returns whether this session accepts contact-related observations.
    #[must_use]
    pub const fn contacts_enabled(&self) -> bool {
        self.contacts_enabled
    }

    /// Checks an observation against this catalogue's rule masks and contact options.
    #[must_use]
    pub fn allows_observation(&self, observation: &Observation) -> bool {
        observation.validate().is_ok()
            && observation.wheel_edges & !self.wheel_only_mask == 0
            && !matches!(observation.held, HeldUpdate::Replace(mask) if mask & !self.held_mask != 0)
            && observation
                .gesture
                .is_none_or(|gesture| self.gesture_binding(gesture.kind).is_some())
    }
}

impl Observation {
    pub(super) fn validate(&self) -> Result<(), WireError> {
        if self.generation == 0 || self.sequence == 0 || self.connection_id == 0 {
            return Err(WireError::InvalidField {
                field: "observation identity",
            });
        }
        let timed = self.captured_qpc != 0;
        let has_gesture = self.gesture.is_some();
        let canonical = match self.held {
            HeldUpdate::Unchanged => timed && (has_gesture || self.wheel_edges != 0),
            HeldUpdate::Replace(_) => timed,
            HeldUpdate::DropTouch => self.wheel_edges == 0 && timed == has_gesture,
        };
        if !canonical {
            return Err(WireError::InvalidField {
                field: "observation effects",
            });
        }
        if let Some(gesture) = self.gesture
            && (!gesture.kind.is_gesture()
                || (gesture.kind == BindingKind::Tap) != (gesture.tap_token != 0))
        {
            return Err(WireError::InvalidField {
                field: "observation gesture",
            });
        }
        Ok(())
    }
}

#[derive(Default)]
struct BindingFeatures {
    held_mask: u64,
    wheel_only_mask: u64,
    touch_mask: u64,
    has_gestures: bool,
    tap_has_left_mouse: bool,
}

fn inspect_bindings(
    bindings: &[Binding],
    actions: &[Action],
) -> Result<BindingFeatures, WireError> {
    let mut result = BindingFeatures::default();
    let mut first = 0;
    let mut previous_kind = BindingKind::Physical;
    for (index, binding) in bindings.iter().enumerate() {
        let physical = binding.kind == BindingKind::Physical;
        if !physical && !binding.kind.is_gesture() {
            return Err(WireError::InvalidField {
                field: "binding kind",
            });
        }
        if binding
            .kind
            .indexed_gesture_index()
            .is_some_and(|slot| slot != index)
        {
            return Err(WireError::InvalidField {
                field: "indexed gesture slot",
            });
        }
        if (physical && previous_kind != BindingKind::Physical)
            || (!physical && (binding.kind <= previous_kind || binding.touch_dependent))
        {
            return Err(WireError::InvalidField {
                field: "binding order",
            });
        }
        if binding.count == 0 || usize::from(binding.first) != first {
            return Err(WireError::InvalidField {
                field: "binding action span",
            });
        }
        let end = first + usize::from(binding.count);
        let list = actions.get(first..end).ok_or(WireError::InvalidField {
            field: "binding action span",
        })?;
        let (has_held, has_left_mouse) = inspect_actions(list)?;
        if physical {
            let bit = 1_u64 << index;
            if has_held {
                result.held_mask |= bit;
            } else {
                result.wheel_only_mask |= bit;
            }
            if binding.touch_dependent {
                result.touch_mask |= bit;
            }
        } else {
            result.has_gestures = true;
            result.tap_has_left_mouse |= binding.kind == BindingKind::Tap && has_left_mouse;
        }
        previous_kind = binding.kind;
        first = end;
    }
    if first != actions.len() {
        return Err(WireError::InvalidField {
            field: "unreferenced actions",
        });
    }
    Ok(result)
}

fn inspect_actions(actions: &[Action]) -> Result<(bool, bool), WireError> {
    let mut seen = [false; crate::TARGET_COUNT];
    let mut has_held = false;
    let mut has_left_mouse = false;
    for &action in actions {
        if let Action::Held(target) = action {
            if seen[target.index()] {
                return Err(WireError::InvalidField {
                    field: "duplicate held action",
                });
            }
            seen[target.index()] = true;
            has_held = true;
            has_left_mouse |= target.is_left_mouse();
        }
    }
    Ok((has_held, has_left_mouse))
}
