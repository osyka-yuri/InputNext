use super::{
    CompletionError, DeliveryError, Direction, Operation, OperationId, TARGET_COUNT, Target,
};
use crate::keys::KEY_COUNT;
use crate::targets::MOUSE_BUTTON_COUNT;

const WORD_BITS: usize = u64::BITS as usize;
const TARGET_WORDS: usize = TARGET_COUNT.div_ceil(WORD_BITS);

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
enum MouseSuppression {
    None,
    RejectedPress,
    InterruptedHold,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub(super) enum OwnerKind {
    Persistent,
    Temporary,
}

/// Desired owner counts and confirmed native state for every keyboard/mouse target.
///
/// Insertion ranks and bits change only after a successful native operation. They record cleanup
/// debt independently of the current rule catalogue or its desired owners.
#[derive(Debug)]
pub(super) struct Ledger {
    persistent_owners: [u16; TARGET_COUNT],
    temporary_owners: [u16; TARGET_COUNT],
    inserted: [u64; TARGET_WORDS],
    insertion_rank: [u64; TARGET_COUNT],
    suppressed_mouse: [MouseSuppression; MOUSE_BUTTON_COUNT],
    in_flight: Option<Operation>,
    next_operation_id: Option<u64>,
    release_cursor: Option<u64>,
}

impl Ledger {
    pub(super) const fn new() -> Self {
        Self {
            persistent_owners: [0; TARGET_COUNT],
            temporary_owners: [0; TARGET_COUNT],
            inserted: [0; TARGET_WORDS],
            insertion_rank: [0; TARGET_COUNT],
            suppressed_mouse: [MouseSuppression::None; MOUSE_BUTTON_COUNT],
            in_flight: None,
            next_operation_id: Some(1),
            release_cursor: None,
        }
    }

    pub(super) fn can_start_generation(&self) -> bool {
        self.in_flight.is_none() && !self.has_inserted_targets()
    }

    pub(super) fn reset_release_cursor(&mut self) {
        self.release_cursor = None;
    }

    pub(super) fn adjust_owner(&mut self, target: Target, owner: OwnerKind, add: bool) {
        let index = target.index();
        let count = match owner {
            OwnerKind::Persistent => &mut self.persistent_owners[index],
            OwnerKind::Temporary => &mut self.temporary_owners[index],
        };
        if add {
            debug_assert!(*count < u16::MAX);
            *count += 1;
        } else {
            debug_assert!(*count > 0);
            *count -= 1;
        }
    }

    pub(super) fn persistent_owner_count(&self, target: Target) -> u16 {
        self.persistent_owners[target.index()]
    }

    /// Whether this target is already satisfied or no longer requires a down operation.
    pub(super) fn action_is_satisfied(&self, target: Target, drag_owner: Option<usize>) -> bool {
        let index = target.index();
        self.is_inserted(index) || !self.target_is_desired(index, drag_owner)
    }

    pub(super) fn begin_down(&mut self, target: Target) -> Result<Operation, DeliveryError> {
        self.begin_operation(target, Direction::Down)
    }

    pub(super) fn begin_next_release(
        &mut self,
        drag_owner: Option<usize>,
    ) -> Result<Option<Operation>, DeliveryError> {
        if self.in_flight.is_some() {
            return Ok(None);
        }
        let Some(index) = self.find_pending_release(drag_owner) else {
            return Ok(None);
        };
        let target = Target::from_index(index).ok_or(DeliveryError::LedgerInvariant)?;
        self.begin_operation(target, Direction::Up).map(Some)
    }

    #[must_use]
    pub(super) fn next_release_target(&self, drag_owner: Option<usize>) -> Option<Target> {
        if self.in_flight.is_some() {
            return None;
        }
        self.find_pending_release(drag_owner)
            .and_then(Target::from_index)
    }

    fn begin_operation(
        &mut self,
        target: Target,
        direction: Direction,
    ) -> Result<Operation, DeliveryError> {
        if self.in_flight.is_some() {
            return Err(DeliveryError::LedgerInvariant);
        }
        let id = self.allocate_operation_id()?;
        let operation = Operation {
            id,
            target,
            direction,
        };
        self.in_flight = Some(operation);
        Ok(operation)
    }

    pub(super) fn allocate_operation_id(&mut self) -> Result<OperationId, DeliveryError> {
        let id = self
            .next_operation_id
            .ok_or(DeliveryError::OperationIdExhausted)?;
        self.next_operation_id = id.checked_add(1);
        Ok(OperationId(id))
    }

    pub(super) fn has_in_flight(&self) -> bool {
        self.in_flight.is_some()
    }

    /// Records a native completion, preserving debt after failed Ups and late successful Downs.
    pub(super) fn complete_operation(
        &mut self,
        id: OperationId,
        succeeded: bool,
    ) -> Result<Operation, CompletionError> {
        let Some(operation) = self.in_flight else {
            return Err(CompletionError::NoOperationInFlight);
        };
        if operation.id != id {
            return Err(CompletionError::WrongOperation);
        }
        if succeeded {
            let index = operation.target.index();
            let word = &mut self.inserted[index / WORD_BITS];
            let bit = 1_u64 << (index % WORD_BITS);
            match operation.direction {
                Direction::Down => {
                    self.insertion_rank[index] = operation.id.get();
                    *word |= bit;
                }
                Direction::Up => {
                    if self.release_cursor == Some(self.insertion_rank[index]) {
                        self.release_cursor = None;
                    }
                    *word &= !bit;
                    self.insertion_rank[index] = 0;
                }
            }
        } else if operation.direction == Direction::Up {
            // Continue through older releases before retrying this failed target. Once the
            // descending insertion-rank pass wraps, this target is retried fairly.
            self.release_cursor = Some(self.insertion_rank[operation.target.index()]);
        }
        self.in_flight = None;
        Ok(operation)
    }

    pub(super) fn abandon_down(&mut self, id: OperationId) -> Result<Operation, CompletionError> {
        let Some(operation) = self.in_flight else {
            return Err(CompletionError::NoOperationInFlight);
        };
        if operation.id != id || operation.direction != Direction::Down {
            return Err(CompletionError::WrongOperation);
        }
        self.in_flight = None;
        Ok(operation)
    }

    pub(super) fn suppress_rejected_mouse_down(&mut self, target: Target) {
        let target_index = target.index();
        if target.is_mouse() && self.persistent_owners[target_index] != 0 {
            self.suppressed_mouse[target_index - KEY_COUNT] = MouseSuppression::RejectedPress;
        }
    }

    /// Suppresses inserted mouse buttons while a physical or drag owner remains active.
    pub(super) fn suppress_inserted_mouse(&mut self, drag_owner: Option<usize>) {
        for index in 0..MOUSE_BUTTON_COUNT {
            let target_index = KEY_COUNT + index;
            if self.is_inserted(target_index)
                && (self.owner_count(target_index) > 0 || drag_owner == Some(target_index))
            {
                self.suppressed_mouse[index] = MouseSuppression::InterruptedHold;
            }
        }
    }

    pub(super) fn has_inserted_targets(&self) -> bool {
        self.inserted.iter().any(|word| *word != 0)
    }

    pub(super) fn has_inserted_mouse(&self) -> bool {
        (KEY_COUNT..TARGET_COUNT).any(|index| self.is_inserted(index))
    }

    pub(super) fn has_interrupted_mouse_hold(&self) -> bool {
        self.suppressed_mouse
            .contains(&MouseSuppression::InterruptedHold)
    }

    pub(super) fn can_admit_drag(&self, target_index: usize, inserted: bool) -> bool {
        self.in_flight.is_none()
            && self.owner_count(target_index) == 0
            && self.is_inserted(target_index) == inserted
            && self.suppressed_mouse[target_index - KEY_COUNT] == MouseSuppression::None
    }

    pub(super) fn clear_mouse_suppression_if_unowned(&mut self, drag_owner: Option<usize>) {
        for mouse_index in 0..MOUSE_BUTTON_COUNT {
            let target_index = KEY_COUNT + mouse_index;
            if self.owner_count(target_index) == 0 && drag_owner != Some(target_index) {
                self.suppressed_mouse[mouse_index] = MouseSuppression::None;
            }
        }
    }

    pub(super) fn is_inserted(&self, target_index: usize) -> bool {
        self.insertion_rank[target_index] != 0
    }

    fn owner_count(&self, target_index: usize) -> u16 {
        self.persistent_owners[target_index] + self.temporary_owners[target_index]
    }

    fn target_is_desired(&self, target_index: usize, drag_owner: Option<usize>) -> bool {
        (self.owner_count(target_index) > 0 || drag_owner == Some(target_index))
            && !self.mouse_is_suppressed(target_index)
    }

    fn mouse_is_suppressed(&self, target_index: usize) -> bool {
        target_index >= KEY_COUNT
            && self.suppressed_mouse[target_index - KEY_COUNT] != MouseSuppression::None
    }

    fn find_pending_release(&self, drag_owner: Option<usize>) -> Option<usize> {
        let mut newest_below = None;
        let mut newest = None;
        for (word_index, mut word) in self.inserted.iter().copied().enumerate() {
            while word != 0 {
                let index = word_index * WORD_BITS + word.trailing_zeros() as usize;
                word &= word - 1;
                if self.target_is_desired(index, drag_owner) {
                    continue;
                }
                let rank = self.insertion_rank[index];
                if newest.is_none_or(|(_, current)| rank > current) {
                    newest = Some((index, rank));
                }
                if self.release_cursor.is_some_and(|cursor| rank < cursor)
                    && newest_below.is_none_or(|(_, current)| rank > current)
                {
                    newest_below = Some((index, rank));
                }
            }
        }
        newest_below.or(newest).map(|(index, _)| index)
    }
}
