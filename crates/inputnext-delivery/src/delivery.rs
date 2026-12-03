//! Bounded pure reducer for desired rule ownership and confirmed native input state.

use crate::targets::{TARGET_COUNT, Target, WheelAxis, WheelDirection};
use crate::wire::{Action, HeldUpdate, Message, Observation, SessionConfiguration};

mod gestures;
mod ledger;
mod observation;
mod planner;

/// Maximum number of resident controller connections in one generation.
pub const MAX_CONNECTIONS: usize = 16;

/// Which native transition the single delivery worker should attempt.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Direction {
    /// Insert a target-down transition.
    Down,
    /// Insert a target-up transition.
    Up,
}

/// Opaque token that ties one native completion to its admitted attempt.
#[derive(Clone, Copy, Debug, Eq, Hash, PartialEq)]
pub struct OperationId(u64);

impl OperationId {
    /// Returns the monotonically increasing diagnostic identifier.
    #[must_use]
    pub const fn get(self) -> u64 {
        self.0
    }
}

/// One admitted native keyboard or mouse-button transition.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Operation {
    /// Unique completion token for this attempt.
    pub id: OperationId,
    /// Keyboard key or mouse button whose state is changing.
    pub target: Target,
    /// Whether the attempt is a target-down or target-up.
    pub direction: Direction,
}

/// Origin metadata the worker must revalidate before a new target-down.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum OperationSource {
    /// The target has an active persistent physical-rule owner, or this is cleanup Up work.
    Physical,
    /// The target exists only because of one timestamped touch observation.
    Contact {
        /// Delivery generation that admitted the contact observation.
        generation: u64,
        /// Input connection that recognized the contact.
        connection_id: u64,
        /// Capture time in the host QPC clock domain.
        captured_qpc: u64,
    },
}

/// One held target transition requested by the reducer.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct PendingOperation {
    /// Completion token for this action.
    pub id: OperationId,
    /// Native target transition to attempt.
    pub operation: Operation,
    /// Origin used for admission and freshness checks.
    pub source: OperationSource,
    /// Whether this exact exclusive Tap LMB Down can begin tap-to-drag authorization.
    pub permits_drag: bool,
    /// Tap token paired only with its own LMB Down and eventual Up.
    pub tap_token: u64,
}

/// One wheel occurrence in an ordered action plan.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct PendingWheel {
    /// Completion token for this one-shot action.
    pub id: OperationId,
    /// Wheel detent to send.
    pub direction: WheelDirection,
    /// Origin used for admission and freshness checks.
    pub source: OperationSource,
}

/// Next action selected from the current bounded observation plan.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum PendingAction {
    /// A held key or mouse-button transition.
    Held(PendingOperation),
    /// One one-shot wheel detent.
    Wheel(PendingWheel),
}

/// Why a pending operation is resolved without a native attempt.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum SkipReason {
    /// Native admission locally denied this action; the remainder of the plan may continue.
    LocalDenial,
    /// Its contact authority became stale before native insertion.
    ContactInvalidated,
}

/// Result of applying a generation-scoped message.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum ApplyOutcome {
    /// Message atomically changed reducer state or consumed a valid observation.
    Applied,
    /// The generation is no longer current.
    IgnoredStaleGeneration,
    /// Its global sequence is not newer than the last accepted frame.
    IgnoredStaleSequence,
    /// Pointer event belongs to a connection that is not the selected ready owner.
    IgnoredPointerOwner,
    /// Motion from the ready owner is suppressed until an interrupted mouse hold ends.
    IgnoredInterruptedHold,
    /// Scroll detents were admitted without changing held ownership.
    Scroll { steps: i16, axis: WheelAxis },
    /// A tap-authorized drag begin requires a native left-button down.
    DragDown {
        operation: Operation,
        tap_token: u64,
        tap_captured_qpc: u64,
    },
    /// The message is structurally valid but the drag has no current authority.
    IgnoredUnadmittedDrag,
}

/// Current generation's one selected pointer connection.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum PointerState {
    /// No connection has claimed pointer control.
    Unselected,
    /// The selected connection must report a fresh neutral frame before movement resumes.
    AwaitNeutral(u64),
    /// The selected connection may submit pointer movement.
    Ready(u64),
}

/// Structural or lifecycle error while reducing an otherwise decoded message.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum DeliveryError {
    /// A new generation cannot start while a native attempt or inserted target remains.
    CleanupPending,
    /// A grant arrived before the current generation was revoked.
    GenerationAlreadyActive,
    /// A connection identifier was already registered in this generation.
    DuplicateConnection,
    /// No fixed connection slot is available.
    ConnectionCapacity,
    /// Activity, touch invalidation, or retirement referenced an identifier without a baseline.
    UnbaselinedConnection,
    /// A constructed message bypassed the wire codec's field validation.
    InvalidMessage,
    /// A new observation arrived before the previous plan or its release debt settled.
    PlanStillActive,
    /// Operation identifiers were exhausted instead of being reused.
    OperationIdExhausted,
    /// An inserted or desired target violated an internal bounded-catalogue invariant.
    LedgerInvariant,
}

/// Error when completing a native operation other than the one currently admitted.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum CompletionError {
    /// There is no native attempt in flight.
    NoOperationInFlight,
    /// The token does not identify the current attempt.
    WrongOperation,
}

#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
struct Connection {
    id: u64,
    active_bindings: u64,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
struct ContactGroup {
    connection_id: u64,
    generation: u64,
    captured_qpc: u64,
    binding_id: u8,
    tap_token: u64,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
enum OutstandingKind {
    Release,
    PlannedHeld(u8),
    PlannedWheel(u8),
    DetachedHeld,
    DetachedWheel,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
struct Outstanding {
    id: OperationId,
    kind: OutstandingKind,
}

/// Fixed-capacity system-input ownership reducer.
///
/// Physical rule owners and one transient gesture group feed the same ledger. Desired ownership
/// is separate from confirmed native insertion: successful Ups discharge obligations, failed
/// Ups retain them, and a late successful Down always becomes cleanup debt.
#[derive(Debug)]
pub struct DeliveryReducer {
    configuration: SessionConfiguration,
    gestures: gestures::Gestures,
    ledger: ledger::Ledger,
    plan: planner::Plan,
    connections: [Connection; MAX_CONNECTIONS],
    contact_group: Option<ContactGroup>,
    outstanding: Option<Outstanding>,
    generation: Option<u64>,
    last_generation: u64,
    last_sequence: u64,
}

impl DeliveryReducer {
    /// Creates a reducer with the exact immutable rule/action catalogue advertised at startup.
    #[must_use]
    pub const fn new(configuration: SessionConfiguration) -> Self {
        Self {
            configuration,
            gestures: gestures::Gestures::new(),
            ledger: ledger::Ledger::new(),
            plan: planner::Plan::new(),
            connections: [Connection {
                id: 0,
                active_bindings: 0,
            }; MAX_CONNECTIONS],
            contact_group: None,
            outstanding: None,
            generation: None,
            last_generation: 0,
            last_sequence: 0,
        }
    }

    /// Returns the exact immutable catalogue installed in this reducer.
    #[must_use]
    pub const fn session_configuration(&self) -> &SessionConfiguration {
        &self.configuration
    }

    /// Applies one decoded message in full, without performing native delivery.
    ///
    /// # Errors
    ///
    /// Returns [`DeliveryError`] when the message is structurally invalid for the current
    /// generation, arrives before an earlier plan settles, or exceeds fixed connection capacity.
    pub fn apply(&mut self, message: &Message) -> Result<ApplyOutcome, DeliveryError> {
        match message {
            Message::Grant { generation } => self.grant(*generation),
            Message::Revoke { generation } | Message::Reset { generation } => {
                Ok(self.revoke(*generation))
            }
            Message::Baseline {
                generation,
                sequence,
                connection_id,
                captured_qpc,
            } => self.register_connection(*generation, *sequence, *connection_id, *captured_qpc),
            Message::Observation(observation) => self.apply_observation(observation),
            Message::Retire {
                generation,
                sequence,
                connection_id,
            } => self.retire_connection(*generation, *sequence, *connection_id),
            Message::PointerReady { .. }
            | Message::PointerLost { .. }
            | Message::Move { .. }
            | Message::Scroll { .. }
            | Message::Drag { .. } => self.apply_pointer_message(message),
            Message::Error { .. }
            | Message::Ping { .. }
            | Message::Pong { .. }
            | Message::Close => Err(DeliveryError::InvalidMessage),
        }
    }

    /// Consumes a valid Observation whose optional effects were discarded as stale by the worker.
    /// Only a sanitized effectless Unchanged frame is accepted; this reserves its sequence so a
    /// delayed copy cannot replay an impulse later.
    ///
    /// # Errors
    ///
    /// Returns [`DeliveryError::InvalidMessage`] for a frame that still has effects and lifecycle
    /// errors for an invalid sequence or unbaselined connection.
    pub fn discard_observation(
        &mut self,
        observation: &Observation,
    ) -> Result<ApplyOutcome, DeliveryError> {
        if let Some(outcome) =
            self.check_generation_sequence(observation.generation, observation.sequence)?
        {
            return Ok(outcome);
        }
        if observation.held != HeldUpdate::Unchanged
            || observation.wheel_edges != 0
            || observation.gesture.is_some()
            || observation.connection_id == 0
            || observation.captured_qpc == 0
        {
            return Err(DeliveryError::InvalidMessage);
        }
        if self.find_connection(observation.connection_id).is_none() {
            return Err(DeliveryError::UnbaselinedConnection);
        }
        self.last_sequence = observation.sequence;
        Ok(ApplyOutcome::Applied)
    }

    /// Returns whether a frame belongs to the current generation and advances sequence.
    ///
    /// Workers use this read-only guard before age or pointer-epoch checks that might cancel
    /// gesture state. The mutating apply path repeats the same check before committing a frame.
    #[must_use]
    pub fn is_current_frame(&self, generation: u64, sequence: u64) -> bool {
        sequence != 0 && self.accept_generation(generation) && self.accept_sequence(sequence)
    }

    fn register_connection(
        &mut self,
        generation: u64,
        sequence: u64,
        connection_id: u64,
        captured_qpc: u64,
    ) -> Result<ApplyOutcome, DeliveryError> {
        if let Some(outcome) = self.check_generation_sequence(generation, sequence)? {
            return Ok(outcome);
        }
        if connection_id == 0 || captured_qpc == 0 {
            return Err(DeliveryError::InvalidMessage);
        }
        if self.find_connection(connection_id).is_some() {
            return Err(DeliveryError::DuplicateConnection);
        }
        let slot = self
            .connections
            .iter_mut()
            .find(|connection| connection.id == 0)
            .ok_or(DeliveryError::ConnectionCapacity)?;
        *slot = Connection {
            id: connection_id,
            active_bindings: 0,
        };
        self.last_sequence = sequence;
        Ok(ApplyOutcome::Applied)
    }

    fn retire_connection(
        &mut self,
        generation: u64,
        sequence: u64,
        connection_id: u64,
    ) -> Result<ApplyOutcome, DeliveryError> {
        if let Some(outcome) = self.check_generation_sequence(generation, sequence)? {
            return Ok(outcome);
        }
        if connection_id == 0 {
            return Err(DeliveryError::InvalidMessage);
        }
        let Some(index) = self.find_connection(connection_id) else {
            return Err(DeliveryError::UnbaselinedConnection);
        };
        self.require_settled_plan()?;
        self.replace_connection_state(index, 0);
        self.cancel_contact(connection_id);
        if self.pointer_owner() == Some(connection_id) {
            self.gestures.reset_pointer();
            self.gestures.cancel_pointer_gestures(Some(connection_id));
        }
        self.connections[index] = Connection::default();
        self.last_sequence = sequence;
        Ok(ApplyOutcome::Applied)
    }

    /// Returns the next pending held transition or wheel occurrence.
    /// `None` means this observation's planned actions and all resulting release obligations are
    /// settled; physical held targets may remain inserted under current persistent owners.
    ///
    /// # Errors
    ///
    /// Returns [`DeliveryError::OperationIdExhausted`] or [`DeliveryError::LedgerInvariant`] if
    /// the bounded operation ledger cannot issue the next transition.
    pub fn next_action(&mut self) -> Result<Option<PendingAction>, DeliveryError> {
        if self.outstanding.is_some() || self.ledger.has_in_flight() {
            return Ok(None);
        }
        let drag_owner = self.gestures.drag_owner_target();
        if let Some(operation) = self.ledger.begin_next_release(drag_owner)? {
            self.gestures.on_release_started(operation);
            let tap_token = self.gestures.tap_token_for_up(operation.target);
            self.outstanding = Some(Outstanding {
                id: operation.id,
                kind: OutstandingKind::Release,
            });
            return Ok(Some(PendingAction::Held(PendingOperation {
                id: operation.id,
                operation,
                source: OperationSource::Physical,
                permits_drag: false,
                tap_token,
            })));
        }

        loop {
            let Some(index) = self.plan.next_node() else {
                self.plan.clear();
                return Ok(None);
            };
            match self.plan.action(index) {
                planner::PlannedAction::Held(target) => {
                    if self
                        .ledger
                        .action_is_satisfied(target, self.gestures.drag_owner_target())
                    {
                        self.plan.mark_done(index);
                        self.finish_contact_if_settled();
                        continue;
                    }
                    let operation = self.ledger.begin_down(target)?;
                    let node = self.plan.node(index);
                    let source = self.operation_source(node.is_physical(), node.is_contact());
                    let permits_drag = node.is_tap_candidate()
                        && source != OperationSource::Physical
                        && self.contact_group.is_some();
                    let tap_token = if permits_drag {
                        self.contact_group
                            .filter(|contact| {
                                self.configuration.actions(contact.binding_id).iter().any(
                                |action| matches!(action, Action::Held(item) if *item == target),
                            )
                            })
                            .map_or(0, |contact| contact.tap_token)
                    } else {
                        self.gestures.tap_token_for_up(target)
                    };
                    if permits_drag && let Some(contact) = self.contact_group {
                        self.gestures.begin_tap_down(
                            target,
                            operation.id,
                            tap_token,
                            contact.captured_qpc,
                            contact.generation,
                            contact.connection_id,
                        );
                    }
                    self.outstanding = Some(Outstanding {
                        id: operation.id,
                        kind: OutstandingKind::PlannedHeld(index),
                    });
                    return Ok(Some(PendingAction::Held(PendingOperation {
                        id: operation.id,
                        operation,
                        source,
                        permits_drag,
                        tap_token,
                    })));
                }
                planner::PlannedAction::Wheel(direction) => {
                    let node = self.plan.node(index);
                    let source = self.operation_source(node.is_physical(), node.is_contact());
                    let id = self.ledger.allocate_operation_id()?;
                    self.outstanding = Some(Outstanding {
                        id,
                        kind: OutstandingKind::PlannedWheel(index),
                    });
                    return Ok(Some(PendingAction::Wheel(PendingWheel {
                        id,
                        direction,
                        source,
                    })));
                }
            }
        }
    }

    fn operation_source(&self, physical: bool, contact: bool) -> OperationSource {
        if physical {
            return OperationSource::Physical;
        }
        if contact && let Some(group) = self.contact_group {
            return OperationSource::Contact {
                generation: group.generation,
                connection_id: group.connection_id,
                captured_qpc: group.captured_qpc,
            };
        }
        OperationSource::Physical
    }

    /// Resolves exactly the outstanding plan action. Wheel occurrences are consumed regardless of
    /// native success; held Down failures remain pending, while failed Ups retain cleanup debt.
    ///
    /// # Errors
    ///
    /// Returns [`CompletionError`] if `id` does not identify the currently outstanding action.
    pub fn complete_action(
        &mut self,
        id: OperationId,
        succeeded: bool,
    ) -> Result<(), CompletionError> {
        let Some(outstanding) = self.outstanding else {
            return Err(CompletionError::NoOperationInFlight);
        };
        if outstanding.id != id {
            return Err(CompletionError::WrongOperation);
        }
        match outstanding.kind {
            OutstandingKind::PlannedWheel(index) => self.plan.mark_done(index),
            OutstandingKind::DetachedWheel => {}
            OutstandingKind::Release
            | OutstandingKind::PlannedHeld(_)
            | OutstandingKind::DetachedHeld => {
                let operation = self.ledger.complete_operation(id, succeeded)?;
                self.gestures.on_operation_completed(operation, succeeded);
                if let OutstandingKind::PlannedHeld(index) = outstanding.kind {
                    if succeeded {
                        self.plan.mark_done(index);
                    } else {
                        self.plan.mark_pending(index);
                    }
                }
            }
        }
        self.outstanding = None;
        self.finish_contact_if_settled();
        Ok(())
    }

    /// Resolves an unattempted plan action after local denial or contact invalidation.
    ///
    /// # Errors
    ///
    /// Returns [`CompletionError`] if `id` does not identify an outstanding plan action or if an
    /// Up obligation is incorrectly skipped.
    pub fn skip_action(
        &mut self,
        id: OperationId,
        reason: SkipReason,
    ) -> Result<(), CompletionError> {
        let Some(outstanding) = self.outstanding else {
            return Err(CompletionError::NoOperationInFlight);
        };
        if outstanding.id != id {
            return Err(CompletionError::WrongOperation);
        }
        match outstanding.kind {
            OutstandingKind::Release => return Err(CompletionError::WrongOperation),
            OutstandingKind::PlannedWheel(index) => {
                if reason == SkipReason::ContactInvalidated
                    && self.plan.node(index).is_physical()
                    && !self.plan.node(index).is_contact()
                {
                    // This is a physical occurrence deferred by a contact-sensitive probe. Keep
                    // it pending so it follows any transient cleanup Up generated by cancellation.
                    self.plan.mark_pending(index);
                } else {
                    self.plan.mark_done(index);
                }
            }
            OutstandingKind::DetachedWheel => {}
            OutstandingKind::PlannedHeld(index) => {
                let operation = self.ledger.abandon_down(id)?;
                let node = self.plan.node(index);
                match reason {
                    SkipReason::LocalDenial => {
                        if operation.target.is_mouse()
                            && self.ledger.persistent_owner_count(operation.target) != 0
                        {
                            self.ledger.suppress_rejected_mouse_down(operation.target);
                        }
                        if node.is_tap_candidate() {
                            self.gestures.cancel_tap_down(id);
                        }
                        self.plan.mark_done(index);
                    }
                    SkipReason::ContactInvalidated if node.is_physical() => {
                        if node.is_tap_candidate() {
                            self.gestures.cancel_tap_down(id);
                        }
                        self.plan.mark_pending(index);
                    }
                    SkipReason::ContactInvalidated => {
                        if node.is_tap_candidate() {
                            self.gestures.cancel_tap_down(id);
                        }
                        self.plan.mark_done(index);
                    }
                }
            }
            OutstandingKind::DetachedHeld => {
                self.ledger.abandon_down(id)?;
            }
        }
        self.outstanding = None;
        self.finish_contact_if_settled();
        Ok(())
    }

    /// Cancels transient claims and unattempted nodes belonging to one contact connection.
    /// Persistent physical nodes and their precedence constraints remain in the frozen plan.
    pub fn cancel_contact(&mut self, connection_id: u64) {
        if self
            .contact_group
            .is_some_and(|group| group.connection_id == connection_id)
        {
            self.drop_contact_owners();
            self.plan.cancel_contact();
            self.contact_group = None;
        }
        self.gestures.cancel_pointer_gestures(Some(connection_id));
        self.ledger
            .clear_mouse_suppression_if_unowned(self.gestures.drag_owner_target());
    }

    fn drop_contact_owners(&mut self) {
        let Some(group) = self.contact_group else {
            return;
        };
        for action in self.configuration.actions(group.binding_id) {
            if let Action::Held(target) = action {
                self.ledger
                    .adjust_owner(*target, ledger::OwnerKind::Temporary, false);
            }
        }
        self.ledger
            .clear_mouse_suppression_if_unowned(self.gestures.drag_owner_target());
    }

    fn finish_contact_if_settled(&mut self) {
        if self.contact_group.is_some() && !self.plan.has_unresolved_contact_nodes() {
            self.drop_contact_owners();
            self.plan.finish_contact();
            self.contact_group = None;
        }
    }

    fn require_settled_plan(&mut self) -> Result<(), DeliveryError> {
        if self.has_pending_plan() {
            return Err(DeliveryError::PlanStillActive);
        }
        Ok(())
    }

    /// Returns whether the reducer still has actions to deliver for a contact.
    #[must_use]
    pub fn has_active_contact_plan(&self) -> bool {
        self.contact_group.is_some()
    }

    /// Returns whether a planned action or owed release still prevents the next input frame
    /// from being applied. The Windows worker uses this while native retry backoff pauses
    /// operation selection, so it leaves later mandatory frames queued in FIFO order.
    #[must_use]
    pub fn has_pending_plan(&mut self) -> bool {
        self.outstanding.is_some()
            || self.ledger.has_in_flight()
            || !self.plan.is_settled()
            || self
                .ledger
                .next_release_target(self.gestures.drag_owner_target())
                .is_some()
    }

    /// Completes the one direct drag native attempt (as opposed to a planned action).
    ///
    /// # Errors
    ///
    /// Returns [`CompletionError`] when the token is not the current direct drag attempt.
    pub fn complete_operation(
        &mut self,
        id: OperationId,
        succeeded: bool,
    ) -> Result<(), CompletionError> {
        if self.outstanding.is_some() {
            return Err(CompletionError::WrongOperation);
        }
        let operation = self.ledger.complete_operation(id, succeeded)?;
        self.gestures.on_operation_completed(operation, succeeded);
        Ok(())
    }

    /// Returns whether one or more successful keyboard or mouse downs still require release.
    #[must_use]
    pub fn has_inserted_targets(&self) -> bool {
        self.ledger.has_inserted_targets()
    }

    /// Returns whether a successful mouse-button down still requires release.
    #[must_use]
    pub fn has_inserted_mouse(&self) -> bool {
        self.ledger.has_inserted_mouse()
    }

    /// Returns the next target still owed a native Up without admitting a new operation.
    #[must_use]
    pub fn next_release_target(&self) -> Option<Target> {
        self.ledger
            .next_release_target(self.gestures.drag_owner_target())
    }

    /// Suppresses currently inserted mouse buttons after held-window eligibility is lost.
    pub fn suppress_inserted_mouse(&mut self) {
        self.ledger
            .suppress_inserted_mouse(self.gestures.drag_owner_target());
    }

    /// Consumes a native tap completion and arms drag only if worker admission checks pass.
    pub fn finish_completed_tap(&mut self, post_call_admission: impl FnOnce(u64) -> bool) -> bool {
        self.gestures.finish_completed_tap(
            self.generation,
            &self.ledger,
            self.pointer_owner(),
            post_call_admission,
        )
    }

    /// Adds the independent drag owner after a confirmed native down and post-call recheck.
    pub fn install_drag_owner(&mut self, token: u64) -> bool {
        self.gestures
            .install_drag_owner(token, self.generation, &self.ledger, self.pointer_owner())
    }

    /// Cancels the current drag contribution without changing physical source owners.
    pub fn cancel_drag(&mut self) {
        self.gestures.cancel_pointer_gestures(None);
        self.ledger
            .clear_mouse_suppression_if_unowned(self.gestures.drag_owner_target());
    }

    pub(super) fn discard_tap(&mut self) {
        self.gestures.discard_tap();
    }

    fn grant(&mut self, generation: u64) -> Result<ApplyOutcome, DeliveryError> {
        if generation == 0 {
            return Err(DeliveryError::InvalidMessage);
        }
        if generation <= self.last_generation {
            return Ok(ApplyOutcome::IgnoredStaleGeneration);
        }
        if self.generation.is_some() {
            return Err(DeliveryError::GenerationAlreadyActive);
        }
        if self.outstanding.is_some() || !self.ledger.can_start_generation() {
            return Err(DeliveryError::CleanupPending);
        }
        self.generation = Some(generation);
        self.last_generation = generation;
        self.last_sequence = 0;
        self.ledger.reset_release_cursor();
        self.clear_connections();
        self.plan.clear();
        self.contact_group = None;
        self.gestures.reset_pointer();
        self.gestures.cancel_pointer_gestures(None);
        Ok(ApplyOutcome::Applied)
    }

    fn revoke(&mut self, generation: u64) -> ApplyOutcome {
        if self.generation != Some(generation) {
            return ApplyOutcome::IgnoredStaleGeneration;
        }
        self.clear_connections();
        self.drop_contact_owners();
        self.clear_plan();
        self.contact_group = None;
        self.gestures.reset_pointer();
        self.gestures.cancel_pointer_gestures(None);
        self.generation = None;
        ApplyOutcome::Applied
    }

    fn clear_plan(&mut self) {
        if let Some(outstanding) = &mut self.outstanding {
            outstanding.kind = match outstanding.kind {
                OutstandingKind::PlannedHeld(_) => OutstandingKind::DetachedHeld,
                OutstandingKind::PlannedWheel(_) => OutstandingKind::DetachedWheel,
                other => other,
            };
        }
        self.plan.clear();
    }

    fn clear_connections(&mut self) {
        for index in 0..MAX_CONNECTIONS {
            self.replace_connection_state(index, 0);
            self.connections[index] = Connection::default();
        }
    }

    /// Returns the active generation, if system-input delivery is currently granted.
    #[must_use]
    pub const fn generation(&self) -> Option<u64> {
        self.generation
    }

    fn check_generation_sequence(
        &self,
        generation: u64,
        sequence: u64,
    ) -> Result<Option<ApplyOutcome>, DeliveryError> {
        if !self.accept_generation(generation) {
            return Ok(Some(ApplyOutcome::IgnoredStaleGeneration));
        }
        if sequence == 0 {
            return Err(DeliveryError::InvalidMessage);
        }
        if !self.accept_sequence(sequence) {
            return Ok(Some(ApplyOutcome::IgnoredStaleSequence));
        }
        Ok(None)
    }

    fn accept_generation(&self, generation: u64) -> bool {
        self.generation == Some(generation)
    }

    fn accept_sequence(&self, sequence: u64) -> bool {
        sequence > self.last_sequence
    }

    fn find_connection(&self, connection_id: u64) -> Option<usize> {
        self.connections
            .iter()
            .position(|connection| connection.id == connection_id)
    }
}

#[cfg(test)]
mod tests;
