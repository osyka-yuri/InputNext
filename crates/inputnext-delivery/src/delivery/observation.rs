use super::planner::BindingOrigin;
use super::{ApplyOutcome, ContactGroup, DeliveryError, DeliveryReducer};
use crate::wire::{Action, BindingKind, HeldUpdate, Observation};

impl DeliveryReducer {
    pub(super) fn apply_observation(
        &mut self,
        observation: &Observation,
    ) -> Result<ApplyOutcome, DeliveryError> {
        if let Some(outcome) =
            self.check_generation_sequence(observation.generation, observation.sequence)?
        {
            return Ok(outcome);
        }
        if !self.configuration.allows_observation(observation) {
            return Err(DeliveryError::InvalidMessage);
        }
        let Some(connection_index) = self.find_connection(observation.connection_id) else {
            return Err(DeliveryError::UnbaselinedConnection);
        };
        self.require_settled_plan()?;

        let old_bindings = self.connections[connection_index].active_bindings;
        let new_bindings = match observation.held {
            HeldUpdate::Unchanged => old_bindings,
            HeldUpdate::Replace(bindings) => bindings,
            HeldUpdate::DropTouch => old_bindings & !self.configuration.touch_mask(),
        };
        let rising = new_bindings & !old_bindings;
        let newly_active_lmb =
            self.configuration.drag_enabled() && self.bindings_include_left_mouse(rising);

        // Commit every persistent owner delta before planning native operations. Shared targets
        // therefore never see a false release/repress during one atomic observation replacement.
        self.replace_connection_state(connection_index, new_bindings);
        self.last_sequence = observation.sequence;

        if newly_active_lmb {
            self.discard_tap();
        }
        if observation.held == HeldUpdate::DropTouch {
            self.cancel_contact(observation.connection_id);
        }

        self.prepare_observation_plan(observation, rising)?;
        Ok(ApplyOutcome::Applied)
    }

    fn prepare_observation_plan(
        &mut self,
        observation: &Observation,
        rising: u64,
    ) -> Result<(), DeliveryError> {
        self.plan.clear();
        let physical_edges = rising | observation.wheel_edges;
        let mut activated = physical_edges;
        while activated != 0 {
            let binding_id = u8::try_from(activated.trailing_zeros())
                .map_err(|_| DeliveryError::LedgerInvariant)?;
            activated &= activated - 1;
            let actions = self.configuration.actions(binding_id);
            if !self
                .plan
                .add_binding(binding_id, actions, BindingOrigin::Physical, |target| {
                    self.ledger
                        .action_is_satisfied(target, self.gestures.drag_owner_target())
                })
            {
                return Err(DeliveryError::LedgerInvariant);
            }
        }

        if let Some(gesture) = observation.gesture
            && self.pointer_is_ready(observation.connection_id)
        {
            self.discard_tap();
            if let Some(binding_id) = self.configuration.gesture_binding(gesture.kind) {
                let actions = self.configuration.actions(binding_id);
                for action in actions {
                    if let Action::Held(target) = action {
                        self.ledger.adjust_owner(
                            *target,
                            super::ledger::OwnerKind::Temporary,
                            true,
                        );
                    }
                }
                let contact = ContactGroup {
                    connection_id: observation.connection_id,
                    generation: observation.generation,
                    captured_qpc: observation.captured_qpc,
                    binding_id,
                    tap_token: gesture.tap_token,
                };
                let tap_candidate = gesture.kind == BindingKind::Tap
                    && self.configuration.drag_enabled()
                    && actions.iter().any(
                        |action| matches!(action, Action::Held(target) if target.is_left_mouse()),
                    )
                    && !actions.iter().any(|action| {
                        matches!(action, Action::Held(target)
                            if target.is_left_mouse()
                                && self.ledger.persistent_owner_count(*target) != 0)
                    });
                if !self.plan.add_binding(
                    binding_id,
                    actions,
                    BindingOrigin::Contact { tap_candidate },
                    |target| {
                        self.ledger
                            .action_is_satisfied(target, self.gestures.drag_owner_target())
                    },
                ) {
                    return Err(DeliveryError::LedgerInvariant);
                }
                self.contact_group = Some(contact);
            }
        }

        if !self.plan.finalize() {
            return Err(DeliveryError::LedgerInvariant);
        }
        self.finish_contact_if_settled();
        Ok(())
    }

    fn bindings_include_left_mouse(&self, mut bindings: u64) -> bool {
        while bindings != 0 {
            let Ok(binding_id) = u8::try_from(bindings.trailing_zeros()) else {
                return false;
            };
            if self
                .configuration
                .actions(binding_id)
                .iter()
                .any(|action| matches!(action, Action::Held(target) if target.is_left_mouse()))
            {
                return true;
            }
            bindings &= bindings - 1;
        }
        false
    }

    pub(super) fn replace_connection_state(&mut self, index: usize, new_bindings: u64) {
        let old_bindings = self.connections[index].active_bindings;
        let mut changed = old_bindings ^ new_bindings;
        while changed != 0 {
            let Ok(binding_id) = u8::try_from(changed.trailing_zeros()) else {
                return;
            };
            let active = new_bindings & (1_u64 << binding_id) != 0;
            for action in self.configuration.actions(binding_id) {
                if let Action::Held(target) = action {
                    self.ledger
                        .adjust_owner(*target, super::ledger::OwnerKind::Persistent, active);
                }
            }
            changed &= changed - 1;
        }
        self.connections[index].active_bindings = new_bindings;
        self.ledger
            .clear_mouse_suppression_if_unowned(self.gestures.drag_owner_target());
    }
}

impl DeliveryReducer {}
