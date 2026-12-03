use super::{
    ApplyOutcome, DeliveryError, DeliveryReducer, Direction, Message, Operation, OperationId,
    PointerState,
};
use crate::targets::{DragPhase, Target, WheelAxis, valid_scroll_steps};

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
struct Tap {
    token: u64,
    captured_qpc: u64,
    generation: u64,
    connection_id: u64,
    target: Target,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
enum TapDrag {
    Idle,
    TapDown(Tap, OperationId),
    TapHeld(Tap),
    TapUp(Tap, OperationId),
    TapComplete(Tap),
    Armed(Tap),
    DragDown(Tap, OperationId),
    DragConfirmed(Tap),
    Dragging(Tap),
}

impl TapDrag {
    const fn tap(self) -> Option<Tap> {
        match self {
            Self::Idle => None,
            Self::TapDown(tap, _)
            | Self::TapHeld(tap)
            | Self::TapUp(tap, _)
            | Self::TapComplete(tap)
            | Self::Armed(tap)
            | Self::DragDown(tap, _)
            | Self::DragConfirmed(tap)
            | Self::Dragging(tap) => Some(tap),
        }
    }

    const fn drag_started(self) -> bool {
        matches!(
            self,
            Self::DragDown(..) | Self::DragConfirmed(_) | Self::Dragging(_)
        )
    }

    const fn owner(self) -> Option<Tap> {
        match self {
            Self::Dragging(tap) => Some(tap),
            _ => None,
        }
    }

    const fn owner_target(self) -> Option<usize> {
        match self.owner() {
            Some(tap) => Some(tap.target.index()),
            None => None,
        }
    }

    fn begin_release(self, operation: Operation) -> Self {
        match self {
            Self::TapHeld(tap) if tap.target == operation.target => Self::TapUp(tap, operation.id),
            Self::DragConfirmed(tap) if tap.target == operation.target => Self::Idle,
            _ => self,
        }
    }

    fn complete(self, operation: Operation, succeeded: bool) -> Self {
        match self {
            Self::TapDown(tap, id) if id == operation.id => {
                if succeeded {
                    Self::TapHeld(tap)
                } else {
                    Self::Idle
                }
            }
            Self::TapUp(tap, id) if id == operation.id => {
                if succeeded {
                    Self::TapComplete(tap)
                } else {
                    Self::TapHeld(tap)
                }
            }
            Self::DragDown(tap, id) if id == operation.id => {
                if succeeded {
                    Self::DragConfirmed(tap)
                } else {
                    Self::Idle
                }
            }
            Self::Dragging(tap)
                if succeeded
                    && operation.direction == Direction::Up
                    && operation.target == tap.target =>
            {
                Self::Idle
            }
            _ => self,
        }
    }

    fn cancel(self, connection_id: Option<u64>) -> Self {
        if self
            .tap()
            .is_some_and(|tap| connection_id.is_none_or(|selected| selected == tap.connection_id))
        {
            Self::Idle
        } else {
            self
        }
    }

    fn discard_tap(self) -> Self {
        if self.drag_started() {
            self
        } else {
            Self::Idle
        }
    }
}

#[derive(Debug)]
pub(super) struct Gestures {
    pointer_state: PointerState,
    tap_drag: TapDrag,
}

impl Gestures {
    pub(super) const fn new() -> Self {
        Self {
            pointer_state: PointerState::Unselected,
            tap_drag: TapDrag::Idle,
        }
    }

    pub(super) const fn drag_owner_target(&self) -> Option<usize> {
        self.tap_drag.owner_target()
    }

    pub(super) fn on_release_started(&mut self, operation: Operation) {
        self.tap_drag = self.tap_drag.begin_release(operation);
    }

    pub(super) fn tap_token_for_up(&self, target: Target) -> u64 {
        match self.tap_drag {
            TapDrag::TapUp(tap, _) if tap.target == target => tap.token,
            _ => 0,
        }
    }

    pub(super) fn begin_tap_down(
        &mut self,
        target: Target,
        id: OperationId,
        token: u64,
        captured_qpc: u64,
        generation: u64,
        connection_id: u64,
    ) {
        self.tap_drag = TapDrag::TapDown(
            Tap {
                token,
                captured_qpc,
                generation,
                connection_id,
                target,
            },
            id,
        );
    }

    pub(super) fn cancel_tap_down(&mut self, id: OperationId) {
        if matches!(self.tap_drag, TapDrag::TapDown(_, operation_id) if operation_id == id) {
            self.tap_drag = TapDrag::Idle;
        }
    }

    pub(super) fn on_operation_completed(&mut self, operation: Operation, succeeded: bool) {
        self.tap_drag = self.tap_drag.complete(operation, succeeded);
    }

    pub(super) fn reset_pointer(&mut self) {
        self.pointer_state = PointerState::Unselected;
    }

    pub(super) fn discard_tap(&mut self) {
        self.tap_drag = self.tap_drag.discard_tap();
    }

    pub(super) fn cancel_pointer_gestures(&mut self, connection_id: Option<u64>) {
        self.tap_drag = self.tap_drag.cancel(connection_id);
    }

    pub(super) fn finish_completed_tap(
        &mut self,
        generation: Option<u64>,
        ledger: &super::ledger::Ledger,
        pointer_owner: Option<u64>,
        post_call_admission: impl FnOnce(u64) -> bool,
    ) -> bool {
        let TapDrag::TapComplete(tap) = self.tap_drag else {
            return false;
        };
        self.tap_drag = TapDrag::Idle;
        if !post_call_admission(tap.generation) {
            return false;
        }
        if generation != Some(tap.generation)
            || pointer_owner != Some(tap.connection_id)
            || !ledger.can_admit_drag(tap.target.index(), false)
        {
            return false;
        }
        self.tap_drag = TapDrag::Armed(tap);
        true
    }

    pub(super) fn install_drag_owner(
        &mut self,
        token: u64,
        generation: Option<u64>,
        ledger: &super::ledger::Ledger,
        pointer_owner: Option<u64>,
    ) -> bool {
        let TapDrag::DragConfirmed(tap) = self.tap_drag else {
            return false;
        };
        self.tap_drag = TapDrag::Idle;
        if tap.token != token
            || generation != Some(tap.generation)
            || pointer_owner != Some(tap.connection_id)
            || !ledger.can_admit_drag(tap.target.index(), true)
        {
            return false;
        }
        self.tap_drag = TapDrag::Dragging(tap);
        true
    }
}

impl DeliveryReducer {
    /// Returns the selected connection if pointer state is waiting for neutral input or ready.
    #[must_use]
    pub const fn pointer_owner(&self) -> Option<u64> {
        match self.gestures.pointer_state {
            PointerState::Unselected => None,
            PointerState::AwaitNeutral(connection_id) | PointerState::Ready(connection_id) => {
                Some(connection_id)
            }
        }
    }

    /// Returns whether this registered connection currently owns a ready pointer.
    #[must_use]
    pub const fn pointer_is_ready(&self, connection_id: u64) -> bool {
        matches!(self.gestures.pointer_state, PointerState::Ready(selected) if selected == connection_id)
    }

    pub(super) fn apply_pointer_message(
        &mut self,
        message: &Message,
    ) -> Result<ApplyOutcome, DeliveryError> {
        match message {
            Message::PointerReady {
                generation,
                sequence,
                connection_id,
                captured_qpc,
            } => self.pointer_ready(*generation, *sequence, *connection_id, *captured_qpc),
            Message::PointerLost {
                generation,
                sequence,
                connection_id,
            } => self.pointer_lost(*generation, *sequence, *connection_id),
            Message::Move {
                generation,
                sequence,
                connection_id,
                dx,
                dy,
                tap_token,
                ..
            } => self.pointer_move(*generation, *sequence, *connection_id, *dx, *dy, *tap_token),
            Message::Scroll {
                generation,
                sequence,
                connection_id,
                captured_qpc,
                steps,
                axis,
            } => self.apply_scroll(
                *generation,
                *sequence,
                *connection_id,
                *captured_qpc,
                *steps,
                *axis,
            ),
            Message::Drag {
                generation,
                sequence,
                connection_id,
                captured_qpc,
                tap_token,
                phase,
            } => self.apply_drag(
                *generation,
                *sequence,
                *connection_id,
                *captured_qpc,
                *tap_token,
                *phase,
            ),
            _ => Err(DeliveryError::InvalidMessage),
        }
    }

    fn pointer_ready(
        &mut self,
        generation: u64,
        sequence: u64,
        connection_id: u64,
        captured_qpc: u64,
    ) -> Result<ApplyOutcome, DeliveryError> {
        if let Some(outcome) = self.check_generation_sequence(generation, sequence)? {
            return Ok(outcome);
        }
        if !self.configuration.contacts_enabled() || connection_id == 0 || captured_qpc == 0 {
            return Err(DeliveryError::InvalidMessage);
        }
        if self.find_connection(connection_id).is_none() {
            return Err(DeliveryError::UnbaselinedConnection);
        }
        match self.gestures.pointer_state {
            PointerState::AwaitNeutral(selected) if selected == connection_id => {
                self.gestures.pointer_state = PointerState::Ready(connection_id);
            }
            PointerState::Ready(selected) if selected == connection_id => {}
            PointerState::Unselected => {
                self.gestures.pointer_state = PointerState::Ready(connection_id);
            }
            PointerState::AwaitNeutral(_) | PointerState::Ready(_) => {
                self.last_sequence = sequence;
                return Ok(ApplyOutcome::IgnoredPointerOwner);
            }
        }
        self.last_sequence = sequence;
        Ok(ApplyOutcome::Applied)
    }

    fn pointer_lost(
        &mut self,
        generation: u64,
        sequence: u64,
        connection_id: u64,
    ) -> Result<ApplyOutcome, DeliveryError> {
        if let Some(outcome) = self.check_generation_sequence(generation, sequence)? {
            return Ok(outcome);
        }
        if !self.configuration.contacts_enabled() || connection_id == 0 {
            return Err(DeliveryError::InvalidMessage);
        }
        if self.find_connection(connection_id).is_none() {
            return Err(DeliveryError::UnbaselinedConnection);
        }
        if self.pointer_owner() == Some(connection_id) {
            self.gestures.pointer_state = PointerState::AwaitNeutral(connection_id);
            self.cancel_contact(connection_id);
        } else {
            self.last_sequence = sequence;
            return Ok(ApplyOutcome::IgnoredPointerOwner);
        }
        self.last_sequence = sequence;
        Ok(ApplyOutcome::Applied)
    }

    fn pointer_move(
        &mut self,
        generation: u64,
        sequence: u64,
        connection_id: u64,
        dx: i32,
        dy: i32,
        tap_token: u64,
    ) -> Result<ApplyOutcome, DeliveryError> {
        if let Some(outcome) = self.check_generation_sequence(generation, sequence)? {
            return Ok(outcome);
        }
        if !self.configuration.pointer_enabled() || connection_id == 0 || (dx == 0 && dy == 0) {
            return Err(DeliveryError::InvalidMessage);
        }
        if self.find_connection(connection_id).is_none() {
            return Err(DeliveryError::UnbaselinedConnection);
        }
        self.last_sequence = sequence;
        if !self.pointer_is_ready(connection_id) {
            return Ok(ApplyOutcome::IgnoredPointerOwner);
        }
        if tap_token != 0
            && !self.gestures.tap_drag.owner().is_some_and(|drag| {
                drag.token == tap_token
                    && drag.connection_id == connection_id
                    && self.ledger.is_inserted(drag.target.index())
            })
        {
            return Ok(ApplyOutcome::IgnoredUnadmittedDrag);
        }
        if self.ledger.has_interrupted_mouse_hold() {
            return Ok(ApplyOutcome::IgnoredInterruptedHold);
        }
        Ok(ApplyOutcome::Applied)
    }

    fn apply_scroll(
        &mut self,
        generation: u64,
        sequence: u64,
        connection_id: u64,
        captured_qpc: u64,
        steps: i16,
        axis: WheelAxis,
    ) -> Result<ApplyOutcome, DeliveryError> {
        if let Some(outcome) = self.check_generation_sequence(generation, sequence)? {
            return Ok(outcome);
        }
        if !self.configuration.scroll_enabled()
            || connection_id == 0
            || captured_qpc == 0
            || !valid_scroll_steps(steps)
        {
            return Err(DeliveryError::InvalidMessage);
        }
        if self.find_connection(connection_id).is_none() {
            return Err(DeliveryError::UnbaselinedConnection);
        }
        self.last_sequence = sequence;
        if !self.pointer_is_ready(connection_id) {
            return Ok(ApplyOutcome::IgnoredPointerOwner);
        }
        self.gestures.discard_tap();
        Ok(ApplyOutcome::Scroll { steps, axis })
    }

    fn apply_drag(
        &mut self,
        generation: u64,
        sequence: u64,
        connection_id: u64,
        captured_qpc: u64,
        tap_token: u64,
        phase: DragPhase,
    ) -> Result<ApplyOutcome, DeliveryError> {
        if let Some(outcome) = self.check_generation_sequence(generation, sequence)? {
            return Ok(outcome);
        }
        if !self.configuration.drag_enabled()
            || connection_id == 0
            || tap_token == 0
            || (phase == DragPhase::Begin) != (captured_qpc != 0)
        {
            return Err(DeliveryError::InvalidMessage);
        }
        if self.find_connection(connection_id).is_none() {
            return Err(DeliveryError::UnbaselinedConnection);
        }
        if phase == DragPhase::Begin {
            self.require_settled_plan()?;
        }
        self.last_sequence = sequence;
        if phase == DragPhase::Begin {
            return self.begin_drag(generation, connection_id, captured_qpc, tap_token);
        }
        if (phase == DragPhase::Cancel || self.gestures.tap_drag.drag_started())
            && self
                .gestures
                .tap_drag
                .tap()
                .is_some_and(|tap| tap.connection_id == connection_id && tap.token == tap_token)
        {
            self.gestures.tap_drag = TapDrag::Idle;
        }
        self.ledger
            .clear_mouse_suppression_if_unowned(self.gestures.drag_owner_target());
        Ok(ApplyOutcome::Applied)
    }

    fn begin_drag(
        &mut self,
        generation: u64,
        connection_id: u64,
        captured_qpc: u64,
        tap_token: u64,
    ) -> Result<ApplyOutcome, DeliveryError> {
        if !self.pointer_is_ready(connection_id) {
            return Ok(ApplyOutcome::IgnoredPointerOwner);
        }
        let TapDrag::Armed(tap) = self.gestures.tap_drag else {
            return Ok(ApplyOutcome::IgnoredUnadmittedDrag);
        };
        if tap.token != tap_token {
            return Ok(ApplyOutcome::IgnoredUnadmittedDrag);
        }
        self.gestures.tap_drag = TapDrag::Idle;
        let target_index = tap.target.index();
        if tap.generation != generation
            || tap.connection_id != connection_id
            || captured_qpc < tap.captured_qpc
            || !self.ledger.can_admit_drag(target_index, false)
        {
            return Ok(ApplyOutcome::IgnoredUnadmittedDrag);
        }

        let operation = self.ledger.begin_down(tap.target)?;
        self.gestures.tap_drag = TapDrag::DragDown(tap, operation.id);
        Ok(ApplyOutcome::DragDown {
            operation,
            tap_token,
            tap_captured_qpc: tap.captured_qpc,
        })
    }
}
