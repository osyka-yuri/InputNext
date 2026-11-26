//! Bounded pure reducer for desired key ownership and confirmed native key state.

use crate::keys::{KEY_COUNT, KeyCode, SOURCE_COUNT};
use crate::wire::Message;

/// Maximum number of resident controller connections in one generation.
pub const MAX_CONNECTIONS: usize = 16;

/// Source bits for left, right, and unknown-side touchpad clicks.
pub const TOUCH_SOURCE_MASK: u32 = 0b111 << 16;

/// Which native transition the single delivery worker should attempt.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Direction {
    /// Insert a key-down transition.
    Down,
    /// Insert a key-up transition.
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

/// One admitted native key transition.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Operation {
    /// Unique completion token for this attempt.
    pub id: OperationId,
    /// Physical key whose state is changing.
    pub key: KeyCode,
    /// Whether the attempt is a key-down or key-up.
    pub direction: Direction,
}

/// Result of applying a generation-scoped state message.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum ApplyOutcome {
    /// Message atomically changed reducer state.
    Applied,
    /// The generation is no longer current.
    IgnoredStaleGeneration,
    /// Its global sequence is not newer than the last accepted frame.
    IgnoredStaleSequence,
}

/// Structural or lifecycle error while reducing an otherwise decoded message.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum DeliveryError {
    /// A new generation cannot start while a native attempt or key-down debt remains.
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
    /// Operation identifiers were exhausted instead of being reused.
    OperationIdExhausted,
    /// An inserted or desired key had no matching immutable route entry.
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
    active_mask: u32,
}

/// Fixed-capacity keyboard ownership reducer.
///
/// The desired counts derive only from current-generation source masks. The inserted ledger changes
/// only after a native operation reports success, so revocation cannot erase cleanup debt or miss a
/// down that completed late.
#[derive(Debug)]
pub struct DeliveryReducer {
    routes: [Option<KeyCode>; SOURCE_COUNT],
    connections: [Connection; MAX_CONNECTIONS],
    desired_owners: [u16; KEY_COUNT],
    inserted: [bool; KEY_COUNT],
    generation: Option<u64>,
    last_generation: u64,
    last_sequence: u64,
    in_flight: Option<Operation>,
    next_operation_id: Option<u64>,
    next_release_index: usize,
}

impl DeliveryReducer {
    /// Creates a reducer with an immutable source-to-key route table.
    #[must_use]
    pub const fn new(routes: [Option<KeyCode>; SOURCE_COUNT]) -> Self {
        Self {
            routes,
            connections: [Connection {
                id: 0,
                active_mask: 0,
            }; MAX_CONNECTIONS],
            desired_owners: [0; KEY_COUNT],
            inserted: [false; KEY_COUNT],
            generation: None,
            last_generation: 0,
            last_sequence: 0,
            in_flight: None,
            next_operation_id: Some(1),
            next_release_index: 0,
        }
    }

    /// Applies one decoded message in full, with no native delivery side effects.
    ///
    /// # Errors
    ///
    /// Returns [`DeliveryError`] when the message is structurally invalid for the current
    /// generation or exceeds the reducer's connection capacity.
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
            Message::Activity {
                generation,
                sequence,
                connection_id,
                captured_qpc,
                active_mask,
            } => self.apply_activity(
                *generation,
                *sequence,
                *connection_id,
                *captured_qpc,
                *active_mask,
            ),
            Message::Retire {
                generation,
                sequence,
                connection_id,
            } => self.retire_connection(*generation, *sequence, *connection_id),
            Message::TouchLost {
                generation,
                sequence,
                connection_id,
            } => self.invalidate_touch(*generation, *sequence, *connection_id),
            Message::Hello { .. }
            | Message::Ready { .. }
            | Message::Error { .. }
            | Message::Ping { .. }
            | Message::Pong { .. }
            | Message::Close => Err(DeliveryError::InvalidMessage),
        }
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
            active_mask: 0,
        };
        self.last_sequence = sequence;
        Ok(ApplyOutcome::Applied)
    }

    fn apply_activity(
        &mut self,
        generation: u64,
        sequence: u64,
        connection_id: u64,
        captured_qpc: u64,
        active_mask: u32,
    ) -> Result<ApplyOutcome, DeliveryError> {
        if let Some(outcome) = self.check_generation_sequence(generation, sequence)? {
            return Ok(outcome);
        }
        if connection_id == 0 || captured_qpc == 0 || !valid_mask(active_mask) {
            return Err(DeliveryError::InvalidMessage);
        }
        let Some(index) = self.find_connection(connection_id) else {
            return Err(DeliveryError::UnbaselinedConnection);
        };
        self.replace_connection_state(index, active_mask);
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
        self.replace_connection_state(index, 0);
        self.connections[index] = Connection::default();
        self.last_sequence = sequence;
        Ok(ApplyOutcome::Applied)
    }

    fn invalidate_touch(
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
        let active_mask = self.connections[index].active_mask & !TOUCH_SOURCE_MASK;
        self.replace_connection_state(index, active_mask);
        self.last_sequence = sequence;
        Ok(ApplyOutcome::Applied)
    }

    /// Selects at most one native transition, prioritizing releases over presses and rotating
    /// across pending physical keys.
    ///
    /// A failed operation can be retried by calling this again after the caller's retry delay.
    ///
    /// # Errors
    ///
    /// Returns [`DeliveryError::OperationIdExhausted`] rather than reusing an operation token.
    pub fn next_operation(&mut self) -> Result<Option<Operation>, DeliveryError> {
        if self.in_flight.is_some() {
            return Ok(None);
        }

        let key_and_direction = self
            .find_pending_release()
            .map(|index| (index, Direction::Up))
            .or_else(|| {
                (0..KEY_COUNT)
                    .find(|index| !self.inserted[*index] && self.desired_owners[*index] > 0)
                    .map(|index| (index, Direction::Down))
            });
        let Some((key_index, direction)) = key_and_direction else {
            return Ok(None);
        };
        let id = self
            .next_operation_id
            .ok_or(DeliveryError::OperationIdExhausted)?;
        self.next_operation_id = id.checked_add(1);
        let key = self
            .key_at_index(key_index)
            .ok_or(DeliveryError::LedgerInvariant)?;
        let operation = Operation {
            id: OperationId(id),
            key,
            direction,
        };
        self.in_flight = Some(operation);
        Ok(Some(operation))
    }

    /// Returns the next pending release key without admitting an operation.
    ///
    /// The Windows worker uses this read-only view to finish a failed retry pass before
    /// allocating the next operation token.
    #[must_use]
    pub fn next_release_key(&self) -> Option<KeyCode> {
        if self.in_flight.is_some() {
            return None;
        }
        self.find_pending_release()
            .and_then(|index| self.key_at_index(index))
    }

    /// Completes the one admitted native attempt.
    ///
    /// Only successful delivery changes the inserted ledger. A failed release therefore remains
    /// due, and a successful down completed after revocation becomes explicit cleanup debt.
    ///
    /// # Errors
    ///
    /// Returns [`CompletionError`] when there is no current attempt or the token is stale.
    pub fn complete_operation(
        &mut self,
        id: OperationId,
        succeeded: bool,
    ) -> Result<(), CompletionError> {
        let Some(operation) = self.in_flight else {
            return Err(CompletionError::NoOperationInFlight);
        };
        if operation.id != id {
            return Err(CompletionError::WrongOperation);
        }
        if succeeded {
            self.inserted[operation.key.index()] = operation.direction == Direction::Down;
        } else if operation.direction == Direction::Up {
            self.next_release_index = (operation.key.index() + 1) % KEY_COUNT;
        }
        self.in_flight = None;
        Ok(())
    }

    /// Returns the active generation, if keyboard delivery is currently granted.
    #[must_use]
    pub const fn generation(&self) -> Option<u64> {
        self.generation
    }

    /// Returns whether one or more successful native downs still require release.
    #[must_use]
    pub fn has_inserted_keys(&self) -> bool {
        self.inserted.iter().any(|inserted| *inserted)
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
        if self.in_flight.is_some() || self.has_inserted_keys() {
            return Err(DeliveryError::CleanupPending);
        }
        self.generation = Some(generation);
        self.last_generation = generation;
        self.last_sequence = 0;
        self.next_release_index = 0;
        self.clear_connections();
        Ok(ApplyOutcome::Applied)
    }

    fn revoke(&mut self, generation: u64) -> ApplyOutcome {
        if self.generation != Some(generation) {
            return ApplyOutcome::IgnoredStaleGeneration;
        }
        self.clear_connections();
        self.generation = None;
        ApplyOutcome::Applied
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

    fn replace_connection_state(&mut self, index: usize, new_mask: u32) {
        let old_mask = self.connections[index].active_mask;
        let changed_sources = old_mask ^ new_mask;
        let mut source = 0;
        while source < SOURCE_COUNT {
            let source_bit = 1_u32 << source;
            if changed_sources & source_bit != 0
                && let Some(key) = self.routes[source]
            {
                let owner_count = &mut self.desired_owners[key.index()];
                if new_mask & source_bit != 0 {
                    *owner_count += 1;
                } else {
                    *owner_count -= 1;
                }
            }
            source += 1;
        }
        self.connections[index].active_mask = new_mask;
    }

    fn clear_connections(&mut self) {
        for index in 0..MAX_CONNECTIONS {
            self.replace_connection_state(index, 0);
            self.connections[index] = Connection::default();
        }
    }

    fn key_at_index(&self, key_index: usize) -> Option<KeyCode> {
        self.routes
            .iter()
            .flatten()
            .copied()
            .find(|key| key.index() == key_index)
    }

    fn find_pending_release(&self) -> Option<usize> {
        (self.next_release_index..KEY_COUNT)
            .chain(0..self.next_release_index)
            .find(|index| self.inserted[*index] && self.desired_owners[*index] == 0)
    }
}

const fn valid_mask(mask: u32) -> bool {
    mask & !((1_u32 << SOURCE_COUNT) - 1) == 0
}
