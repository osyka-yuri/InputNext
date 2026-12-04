use std::io;
use std::os::windows::io::{AsRawHandle, OwnedHandle};
use std::sync::atomic::Ordering;

use inputnext_delivery::{
    DeliveryReducer, Direction, Message, Observation, Operation, OperationId, OperationSource,
    PendingAction, PendingOperation, PendingWheel, SkipReason, Target, WheelAxis, WheelDirection,
};
use windows_sys::Win32::Foundation::WAIT_TIMEOUT;
use windows_sys::Win32::System::Threading::WaitForSingleObject;

use super::super::super::mouse_admission::{MouseCheck, MouseCheckKind};
use super::super::super::native::qpc_is_fresh;
use super::admission::{ControlSnapshot, ObservedAuthority};
use super::frames::{
    ACTIVITY_MAX_AGE_MS, DragBeginAction, FrameError, POINTER_MOVE_MAX_AGE_MS, PointerMove,
    ScrollAction, TAP_DRAG_MAX_INTERVAL_MS, qpc_fresh,
};
use super::{Control, TargetCheck, WorkerNotifications, emit, emit_delivery_error, fail_worker};

pub(super) const RETRY_DELAYS_MS: [u64; 4] = [4, 16, 64, 250];

pub(super) struct GameWindow<'a> {
    process: &'a OwnedHandle,
    pid: u32,
    desktop: &'a [u16],
}

impl<'a> GameWindow<'a> {
    pub(super) fn new(process: &'a OwnedHandle, pid: u32, desktop: &'a [u16]) -> Self {
        Self {
            process,
            pid,
            desktop,
        }
    }

    pub(super) fn check(
        &self,
        kind: TargetCheck,
        probe: &mut impl FnMut(u32, &[u16], TargetCheck) -> MouseCheck,
    ) -> MouseCheck {
        // SAFETY: the retained process handle has PROCESS_SYNCHRONIZE access.
        if unsafe { WaitForSingleObject(self.process.as_raw_handle().cast(), 0) } != WAIT_TIMEOUT {
            return MouseCheck::DeniedSession;
        }
        probe(self.pid, self.desktop, kind)
    }
}

// The worker alone owns the reducer, observed authority and native cleanup debt.
pub(super) struct Delivery<'a, Uptime> {
    pub(super) reducer: DeliveryReducer,
    pub(super) seen_authority: ObservedAuthority,
    pub(super) retry: RetryState,
    control: &'a Control,
    notifications: &'a WorkerNotifications,
    read_uptime: &'a Uptime,
    contact: Option<ContactAuthority>,
    pending_tap: Option<TapAuthority>,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
struct ContactAuthority {
    generation: u64,
    connection_id: u64,
    captured_qpc: u64,
    pointer_epoch: u64,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
struct TapAuthority {
    token: u64,
    contact: ContactAuthority,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
enum ActionFreshness {
    Fresh,
    ContactInvalid,
    PhysicalExpired,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
enum PhysicalExpiry {
    Revoke,
    Skip,
}

enum DragRejection {
    Authority,
    Contact,
    Local,
    Frame(FrameError),
}

#[derive(Clone, Copy)]
struct PlannedAdmission {
    id: OperationId,
    source: OperationSource,
    physical_qpc: Option<u64>,
    target_check: TargetCheck,
    physical_expiry: PhysicalExpiry,
}

impl<'a, Uptime: Fn() -> u64> Delivery<'a, Uptime> {
    pub(super) fn new(
        reducer: DeliveryReducer,
        control: &'a Control,
        notifications: &'a WorkerNotifications,
        seen_authority: ObservedAuthority,
        read_uptime: &'a Uptime,
    ) -> Self {
        Self {
            reducer,
            control,
            notifications,
            read_uptime,
            seen_authority,
            retry: RetryState::default(),
            contact: None,
            pending_tap: None,
        }
    }
}

#[derive(Debug, Default)]
pub(super) struct RetryState {
    first_failed_release: Option<Target>,
    deadline_ms: Option<u64>,
    delay_index: usize,
    failure_reported: bool,
}

impl RetryState {
    pub(super) fn should_wait(&mut self, now_ms: u64, reducer: &DeliveryReducer) -> bool {
        if let Some(deadline_ms) = self.deadline_ms {
            if now_ms < deadline_ms {
                return true;
            }
            self.deadline_ms = None;
            self.first_failed_release = None;
            return false;
        }

        let next_release = self
            .first_failed_release
            .and_then(|_| reducer.next_release_target());
        match (self.first_failed_release, next_release) {
            (Some(first_failed), Some(next)) if first_failed == next => {
                // After revoke, a full cursor round has tried every pending release once.
                self.start_delay(now_ms);
                true
            }
            (Some(_), None) => {
                self.first_failed_release = None;
                self.delay_index = 0;
                false
            }
            _ => false,
        }
    }

    pub(super) fn failed_release(&mut self, target: Target) {
        if self.first_failed_release.is_none() {
            self.first_failed_release = Some(target);
        }
    }

    pub(super) fn failed_new_input(&mut self, has_release_debt: bool, now_ms: u64) {
        self.first_failed_release = None;
        if !has_release_debt {
            self.start_delay(now_ms);
        }
    }

    pub(super) fn clear(&mut self) {
        *self = Self::default();
    }

    pub(super) fn deadline_ms(&self) -> Option<u64> {
        self.deadline_ms
    }

    fn start_delay(&mut self, now_ms: u64) {
        self.deadline_ms = Some(now_ms.saturating_add(RETRY_DELAYS_MS[self.delay_index]));
        self.delay_index = (self.delay_index + 1).min(RETRY_DELAYS_MS.len() - 1);
    }
}

impl<Uptime: Fn() -> u64> Delivery<'_, Uptime> {
    pub(super) fn apply_pending_revocations(&mut self) -> bool {
        let revoke_epoch = self.control.revoke_epoch.load(Ordering::Acquire);
        let focus_epoch = self.control.focus_epoch.load(Ordering::Acquire);
        let reset_generation = self.control.reset_generation.swap(0, Ordering::AcqRel);
        let authority = ObservedAuthority {
            focus_epoch,
            revoke_epoch,
            power: self.control.power.snapshot(),
        };
        let should_revoke =
            authority != self.seen_authority || self.reducer.generation() == Some(reset_generation);
        self.seen_authority = authority;
        if should_revoke {
            self.revoke();
        }
        should_revoke
    }

    pub(super) fn revoke(&mut self) {
        self.contact = None;
        self.pending_tap = None;
        if let Some(generation) = self.reducer.generation() {
            let _ = self.reducer.apply(&Message::Revoke { generation });
            if !emit(self.notifications, Message::Revoke { generation }) {
                fail_worker(self.control, self.notifications);
            }
        }
    }

    pub(super) fn fail_and_revoke(&mut self) {
        fail_worker(self.control, self.notifications);
        self.revoke();
    }

    pub(super) fn reject_frame(&mut self, error: FrameError) {
        match error {
            FrameError::Rejected => {
                if !emit_delivery_error(self.notifications, 0) {
                    fail_worker(self.control, self.notifications);
                }
                self.revoke();
            }
            FrameError::ClockUnavailable | FrameError::Completion => self.fail_and_revoke(),
        }
    }

    pub(super) fn recheck_held_mouse(
        &mut self,
        probe: impl FnOnce() -> MouseCheck,
        read_qpc: &impl Fn() -> io::Result<(u64, u64)>,
    ) {
        let Some(generation) = self.reducer.generation() else {
            return;
        };
        if !self.ensure_contact_current(read_qpc) {
            return;
        }
        let before = self.control.snapshot();
        let decision = probe();
        let contact_clock = if self.reducer.has_active_contact_plan() {
            let Some(sample) = self.read_qpc_or_reject_frame(read_qpc) else {
                return;
            };
            Some(sample)
        } else {
            None
        };
        let after = self.control.snapshot();
        if !self.post_probe_authority_current(before, after, decision, generation) {
            self.revoke();
            return;
        }
        if let Some((now, frequency)) = contact_clock
            && !self.ensure_contact_current_at(now, frequency)
        {
            return;
        }
        if decision == MouseCheck::DeniedLocally {
            self.reducer.cancel_drag();
            self.reducer.suppress_inserted_mouse();
        }
    }

    pub(super) fn observe_contact(&mut self, observation: Observation, pointer_epoch: u64) {
        self.contact = Some(ContactAuthority {
            generation: observation.generation,
            connection_id: observation.connection_id,
            captured_qpc: observation.captured_qpc,
            pointer_epoch,
        });
    }

    pub(super) fn cancel_contact(&mut self, connection_id: u64) {
        self.reducer.cancel_contact(connection_id);
        self.clear_contact_context(connection_id);
    }

    pub(super) fn clear_contact_context(&mut self, connection_id: u64) {
        if self
            .contact
            .is_some_and(|contact| contact.connection_id == connection_id)
        {
            self.contact = None;
        }
        if self
            .pending_tap
            .is_some_and(|tap| tap.contact.connection_id == connection_id)
        {
            self.pending_tap = None;
        }
    }

    pub(super) fn deliver_action(
        &mut self,
        action: PendingAction,
        physical_qpc: Option<u64>,
        mut probe: impl FnMut(TargetCheck) -> MouseCheck,
        deliver: &mut impl FnMut(Operation) -> io::Result<()>,
        send_wheel: &mut impl FnMut(i16, WheelAxis) -> io::Result<()>,
        read_qpc: &impl Fn() -> io::Result<(u64, u64)>,
    ) -> bool {
        match action {
            PendingAction::Held(pending) => {
                self.deliver_held_action(pending, physical_qpc, &mut probe, deliver, read_qpc)
            }
            PendingAction::Wheel(pending) => {
                self.deliver_wheel_action(pending, physical_qpc, &mut probe, send_wheel, read_qpc)
            }
        }
    }

    fn deliver_held_action(
        &mut self,
        pending: PendingOperation,
        physical_qpc: Option<u64>,
        probe: &mut impl FnMut(TargetCheck) -> MouseCheck,
        deliver: &mut impl FnMut(Operation) -> io::Result<()>,
        read_qpc: &impl Fn() -> io::Result<(u64, u64)>,
    ) -> bool {
        let operation = pending.operation;
        if operation.direction == Direction::Up {
            self.complete_pending_native(pending, deliver(operation), read_qpc);
            return false;
        }
        let kind = if operation.target.is_mouse() {
            TargetCheck::Mouse(MouseCheckKind::NewDown)
        } else {
            TargetCheck::Foreground
        };
        if !self.admit_planned_action(
            PlannedAdmission {
                id: pending.id,
                source: pending.source,
                physical_qpc,
                target_check: kind,
                physical_expiry: PhysicalExpiry::Revoke,
            },
            probe,
            read_qpc,
        ) {
            return false;
        }
        let result = deliver(operation);
        let succeeded = result.is_ok();
        if self.reducer.complete_action(pending.id, succeeded).is_err() {
            fail_worker(self.control, self.notifications);
        }
        if succeeded
            && pending.permits_drag
            && let OperationSource::Contact {
                generation,
                connection_id,
                captured_qpc,
            } = pending.source
            && operation.target.is_left_mouse()
        {
            self.pending_tap = Some(TapAuthority {
                token: pending.tap_token,
                contact: ContactAuthority {
                    generation,
                    connection_id,
                    captured_qpc,
                    pointer_epoch: self
                        .contact
                        .filter(|contact| {
                            contact.generation == generation
                                && contact.connection_id == connection_id
                                && contact.captured_qpc == captured_qpc
                        })
                        .map_or(u64::MAX, |contact| contact.pointer_epoch),
                },
            });
        }
        self.record_native_result(result, None);
        if succeeded && self.reducer.has_active_contact_plan() {
            self.ensure_contact_current(read_qpc);
        }
        succeeded && operation.target.is_mouse()
    }

    fn deliver_wheel_action(
        &mut self,
        pending: PendingWheel,
        physical_qpc: Option<u64>,
        probe: &mut impl FnMut(TargetCheck) -> MouseCheck,
        send: &mut impl FnMut(i16, WheelAxis) -> io::Result<()>,
        read_qpc: &impl Fn() -> io::Result<(u64, u64)>,
    ) -> bool {
        if !self.admit_planned_action(
            PlannedAdmission {
                id: pending.id,
                source: pending.source,
                physical_qpc,
                target_check: TargetCheck::Mouse(MouseCheckKind::NewDown),
                physical_expiry: PhysicalExpiry::Skip,
            },
            probe,
            read_qpc,
        ) {
            return false;
        }
        let (steps, axis) = wheel_detent(pending.direction);
        let result = send(steps, axis);
        if self
            .reducer
            .complete_action(pending.id, result.is_ok())
            .is_err()
        {
            fail_worker(self.control, self.notifications);
        }
        self.record_native_result(result, None);
        false
    }

    fn admit_planned_action(
        &mut self,
        action: PlannedAdmission,
        probe: &mut impl FnMut(TargetCheck) -> MouseCheck,
        read_qpc: &impl Fn() -> io::Result<(u64, u64)>,
    ) -> bool {
        let PlannedAdmission {
            id,
            source,
            physical_qpc,
            target_check,
            physical_expiry,
        } = action;
        let Ok((now, frequency)) = read_qpc() else {
            fail_worker(self.control, self.notifications);
            self.cancel_unauthorized_action(id);
            return false;
        };

        let before = self.control.snapshot();
        let Some(generation) = self.reducer.generation() else {
            self.cancel_unauthorized_action(id);
            return false;
        };
        if !self.generation_is_admitted(generation, before) {
            self.cancel_unauthorized_action(id);
            return false;
        }
        match self.action_source_current_at(source, physical_qpc, now, frequency) {
            ActionFreshness::Fresh => {}
            stale => {
                self.reject_stale_action(id, source, stale, physical_expiry);
                return false;
            }
        }

        let decision = probe(target_check);
        let Ok((now, frequency)) = read_qpc() else {
            fail_worker(self.control, self.notifications);
            self.cancel_unauthorized_action(id);
            return false;
        };

        let after = self.control.snapshot();
        if !self.post_probe_authority_current(before, after, decision, generation) {
            self.cancel_unauthorized_action(id);
            return false;
        }
        match self.action_source_current_at(source, physical_qpc, now, frequency) {
            ActionFreshness::Fresh => {}
            stale => {
                self.reject_stale_action(id, source, stale, physical_expiry);
                return false;
            }
        }
        if decision == MouseCheck::DeniedLocally {
            if self
                .reducer
                .skip_action(id, SkipReason::LocalDenial)
                .is_err()
            {
                fail_worker(self.control, self.notifications);
            }
            return false;
        }
        true
    }

    fn generation_is_admitted(&self, generation: u64, snapshot: ControlSnapshot) -> bool {
        self.reducer.generation() == Some(generation)
            && snapshot.reset_generation != generation
            && snapshot.is_current(self.seen_authority, (self.read_uptime)())
    }

    fn post_probe_authority_current(
        &self,
        before: ControlSnapshot,
        after: ControlSnapshot,
        decision: MouseCheck,
        generation: u64,
    ) -> bool {
        decision != MouseCheck::DeniedSession
            && before.stable_during_probe(after)
            && self.generation_is_admitted(generation, after)
    }

    fn action_source_current_at(
        &self,
        source: OperationSource,
        physical_qpc: Option<u64>,
        now: u64,
        frequency: u64,
    ) -> ActionFreshness {
        let fresh = |captured| qpc_is_fresh(captured, now, frequency, ACTIVITY_MAX_AGE_MS);
        match source {
            OperationSource::Physical => {
                if self.reducer.has_active_contact_plan() && !self.contact_is_fresh(now, frequency)
                {
                    return ActionFreshness::ContactInvalid;
                }
                if physical_qpc.is_some_and(fresh) {
                    ActionFreshness::Fresh
                } else {
                    ActionFreshness::PhysicalExpired
                }
            }
            OperationSource::Contact {
                generation,
                connection_id,
                captured_qpc,
            } => {
                let source_matches = self.contact.is_some_and(|contact| {
                    contact.generation == generation
                        && contact.connection_id == connection_id
                        && contact.captured_qpc == captured_qpc
                        && self.reducer.has_active_contact_plan()
                });
                if !source_matches || !self.contact_is_fresh(now, frequency) {
                    return ActionFreshness::ContactInvalid;
                }
                ActionFreshness::Fresh
            }
        }
    }

    fn contact_is_fresh(&self, now: u64, frequency: u64) -> bool {
        self.contact.is_some_and(|contact| {
            self.reducer.generation() == Some(contact.generation)
                && self.control.pointer_epoch_is_current(contact.pointer_epoch)
                && qpc_is_fresh(contact.captured_qpc, now, frequency, ACTIVITY_MAX_AGE_MS)
        })
    }

    pub(super) fn ensure_contact_current(
        &mut self,
        read_qpc: &impl Fn() -> io::Result<(u64, u64)>,
    ) -> bool {
        if !self.reducer.has_active_contact_plan() {
            return true;
        }
        let Some((now, frequency)) = self.read_qpc_or_reject_frame(read_qpc) else {
            return false;
        };
        self.ensure_contact_current_at(now, frequency)
    }

    fn ensure_contact_current_at(&mut self, now: u64, frequency: u64) -> bool {
        let current =
            !self.reducer.has_active_contact_plan() || self.contact_is_fresh(now, frequency);
        if !current && let Some(contact) = self.contact {
            self.cancel_contact(contact.connection_id);
        } else if !current {
            self.fail_and_revoke();
        }
        current
    }

    fn reject_stale_action(
        &mut self,
        id: OperationId,
        source: OperationSource,
        freshness: ActionFreshness,
        physical_expiry: PhysicalExpiry,
    ) {
        match freshness {
            ActionFreshness::ContactInvalid => {
                if self
                    .reducer
                    .skip_action(id, SkipReason::ContactInvalidated)
                    .is_err()
                {
                    fail_worker(self.control, self.notifications);
                }
                if let Some(connection_id) = action_contact_id_from_source(source)
                    .or(self.contact.map(|contact| contact.connection_id))
                {
                    self.cancel_contact(connection_id);
                } else {
                    fail_worker(self.control, self.notifications);
                    self.revoke();
                }
            }
            ActionFreshness::PhysicalExpired if physical_expiry == PhysicalExpiry::Revoke => {
                if self.reducer.complete_action(id, false).is_err() {
                    fail_worker(self.control, self.notifications);
                }
                self.revoke();
            }
            ActionFreshness::PhysicalExpired => {
                if self
                    .reducer
                    .skip_action(id, SkipReason::LocalDenial)
                    .is_err()
                {
                    fail_worker(self.control, self.notifications);
                }
            }
            ActionFreshness::Fresh => {}
        }
    }

    fn cancel_unauthorized_action(&mut self, id: OperationId) {
        if self.reducer.complete_action(id, false).is_err() {
            fail_worker(self.control, self.notifications);
        }
        self.revoke();
    }

    fn complete_pending_native(
        &mut self,
        pending: PendingOperation,
        result: io::Result<()>,
        read_qpc: &impl Fn() -> io::Result<(u64, u64)>,
    ) {
        let operation = pending.operation;
        let succeeded = result.is_ok();
        if self.reducer.complete_action(pending.id, succeeded).is_err() {
            self.fail_and_revoke();
            return;
        }
        if succeeded
            && operation.direction == Direction::Up
            && operation.target.is_left_mouse()
            && let Some(tap) = self.pending_tap
            && pending.tap_token == tap.token
        {
            self.arm_completed_tap(tap, read_qpc);
        }
        let release_target = (operation.direction == Direction::Up).then_some(operation.target);
        self.record_native_result(result, release_target);
    }

    fn arm_completed_tap(
        &mut self,
        tap: TapAuthority,
        read_qpc: &impl Fn() -> io::Result<(u64, u64)>,
    ) {
        self.pending_tap = None;
        let valid = self.generation_is_admitted(tap.contact.generation, self.control.snapshot())
            && self
                .control
                .pointer_epoch_is_current(tap.contact.pointer_epoch)
            && self.frame_is_fresh(tap.contact.captured_qpc, TAP_DRAG_MAX_INTERVAL_MS, read_qpc)
            && self.generation_is_admitted(tap.contact.generation, self.control.snapshot());
        if valid {
            let _ = self.reducer.finish_completed_tap(|generation| {
                generation == tap.contact.generation
                    && self
                        .control
                        .pointer_epoch_is_current(tap.contact.pointer_epoch)
            });
        } else {
            self.reducer.cancel_drag();
        }
    }

    pub(super) fn deliver_drag_begin(
        &mut self,
        action: DragBeginAction,
        probe: impl FnOnce(TargetCheck) -> MouseCheck,
        deliver: &mut impl FnMut(Operation) -> io::Result<()>,
        read_qpc: &impl Fn() -> io::Result<(u64, u64)>,
    ) -> bool {
        // Selecting the drag operation requires the previous contact plan to be settled.
        let admission = self
            .admit_drag_frame(action, None, MouseCheck::Allowed, read_qpc)
            .and_then(|before| {
                let decision = probe(TargetCheck::Mouse(MouseCheckKind::NewDown));
                self.admit_drag_frame(action, Some(before), decision, read_qpc)
            });
        let before_send = match admission {
            Ok(snapshot) => snapshot,
            Err(rejection) => {
                if self.complete_drag_operation(action.operation.id, false) {
                    match rejection {
                        DragRejection::Authority => self.revoke(),
                        DragRejection::Contact => self.cancel_contact(action.connection_id),
                        DragRejection::Local => self.reducer.cancel_drag(),
                        DragRejection::Frame(error) => self.reject_frame(error),
                    }
                }
                return false;
            }
        };
        let result = deliver(action.operation);
        let succeeded = result.is_ok();
        if !self.complete_drag_operation(action.operation.id, succeeded) {
            return false;
        }
        self.record_native_result(result, None);
        if !succeeded {
            return false;
        }
        // A successful Down enters the ledger before the authority checks. If the
        // drag loses its owner while SendInput runs, the worker still owes the Up.
        let after = self.control.snapshot();
        if !before_send.stable_during_probe(after)
            || !self.generation_is_admitted(action.generation, after)
        {
            self.revoke();
        } else if !self.control.pointer_epoch_is_current(action.pointer_epoch) {
            self.cancel_contact(action.connection_id);
        } else {
            return self.reducer.install_drag_owner(action.tap_token);
        }
        false
    }

    fn admit_drag_frame(
        &self,
        action: DragBeginAction,
        before_probe: Option<ControlSnapshot>,
        decision: MouseCheck,
        read_qpc: &impl Fn() -> io::Result<(u64, u64)>,
    ) -> Result<ControlSnapshot, DragRejection> {
        let fresh = qpc_fresh(action.captured_qpc, ACTIVITY_MAX_AGE_MS, read_qpc)
            .map_err(DragRejection::Frame)?;
        let snapshot = self.control.snapshot();
        if decision == MouseCheck::DeniedSession
            || before_probe.is_some_and(|before| !before.stable_during_probe(snapshot))
            || !self.generation_is_admitted(action.generation, snapshot)
        {
            return Err(DragRejection::Authority);
        }
        if !self.control.pointer_epoch_is_current(action.pointer_epoch) {
            return Err(DragRejection::Contact);
        }
        if !fresh || decision == MouseCheck::DeniedLocally {
            return Err(DragRejection::Local);
        }
        Ok(snapshot)
    }

    pub(super) fn complete_drag_operation(&mut self, id: OperationId, succeeded: bool) -> bool {
        if self.reducer.complete_operation(id, succeeded).is_err() {
            self.fail_and_revoke();
            return false;
        }
        true
    }

    fn frame_is_fresh(
        &mut self,
        captured_qpc: u64,
        max_age_ms: u64,
        read_qpc: &impl Fn() -> io::Result<(u64, u64)>,
    ) -> bool {
        match qpc_fresh(captured_qpc, max_age_ms, read_qpc) {
            Ok(fresh) => fresh,
            Err(error) => {
                self.reject_frame(error);
                false
            }
        }
    }

    pub(super) fn deliver_scroll(
        &mut self,
        action: ScrollAction,
        mut probe: impl FnMut(TargetCheck) -> MouseCheck,
        send: &mut impl FnMut(i16, WheelAxis) -> io::Result<()>,
        read_qpc: &impl Fn() -> io::Result<(u64, u64)>,
    ) {
        let Some((now, frequency)) = self.read_qpc_or_reject_frame(read_qpc) else {
            return;
        };
        let before = self.control.snapshot();
        if !self.generation_is_admitted(action.generation, before) {
            self.revoke();
            return;
        }
        if !qpc_is_fresh(action.captured_qpc, now, frequency, POINTER_MOVE_MAX_AGE_MS)
            || !self.control.pointer_epoch_is_current(action.pointer_epoch)
        {
            return;
        }
        let decision = probe(TargetCheck::Mouse(MouseCheckKind::NewDown));
        let Some((now, frequency)) = self.read_qpc_or_reject_frame(read_qpc) else {
            return;
        };
        let after = self.control.snapshot();
        if !self.post_probe_authority_current(before, after, decision, action.generation) {
            self.revoke();
            return;
        }
        if decision == MouseCheck::DeniedLocally
            || !qpc_is_fresh(action.captured_qpc, now, frequency, POINTER_MOVE_MAX_AGE_MS)
            || !self.control.pointer_epoch_is_current(action.pointer_epoch)
        {
            return;
        }
        self.record_native_result(send(action.steps, action.axis), None);
    }

    fn record_native_result(&mut self, result: io::Result<()>, release_target: Option<Target>) {
        match result {
            Err(error) => {
                if !self.retry.failure_reported {
                    let native_error = error.raw_os_error().unwrap_or_default().cast_unsigned();
                    if !emit_delivery_error(self.notifications, native_error) {
                        fail_worker(self.control, self.notifications);
                    }
                    self.retry.failure_reported = true;
                }
                self.revoke();
                if let Some(target) = release_target {
                    self.retry.failed_release(target);
                } else {
                    self.retry.failed_new_input(
                        self.reducer.has_inserted_targets(),
                        (self.read_uptime)(),
                    );
                }
            }
            Ok(())
                if self.retry.failure_reported
                    && (release_target.is_none() || !self.reducer.has_inserted_targets()) =>
            {
                self.retry.clear();
            }
            Ok(()) => {}
        }
    }

    pub(super) fn deliver_pointer_move(
        &mut self,
        pointer_move: PointerMove,
        pointer_epoch: u64,
        probe: impl FnOnce(TargetCheck) -> MouseCheck,
        send: impl FnOnce(i32, i32) -> io::Result<()>,
        read_qpc: &impl Fn() -> io::Result<(u64, u64)>,
    ) {
        let Some((now, frequency)) = self.read_qpc_or_reject_frame(read_qpc) else {
            return;
        };
        let before = self.control.snapshot();
        if !self.generation_is_admitted(pointer_move.generation, before) {
            self.revoke();
            return;
        }
        if !self.control.pointer_epoch_is_current(pointer_epoch)
            || !qpc_is_fresh(
                pointer_move.captured_qpc,
                now,
                frequency,
                POINTER_MOVE_MAX_AGE_MS,
            )
        {
            return;
        }

        let kind = if self.reducer.has_inserted_mouse() {
            TargetCheck::Mouse(MouseCheckKind::Held)
        } else {
            TargetCheck::Foreground
        };
        let decision = probe(kind);
        let Some((now, frequency)) = self.read_qpc_or_reject_frame(read_qpc) else {
            return;
        };
        let after = self.control.snapshot();
        if !self.post_probe_authority_current(before, after, decision, pointer_move.generation) {
            self.revoke();
            return;
        }
        if decision == MouseCheck::DeniedLocally {
            self.reducer.cancel_drag();
            self.reducer.suppress_inserted_mouse();
            return;
        }
        if !qpc_is_fresh(
            pointer_move.captured_qpc,
            now,
            frequency,
            POINTER_MOVE_MAX_AGE_MS,
        ) || !self.control.pointer_epoch_is_current(pointer_epoch)
        {
            return;
        }
        self.record_native_result(send(pointer_move.dx, pointer_move.dy), None);
    }

    fn read_qpc_or_reject_frame(
        &mut self,
        read_qpc: &impl Fn() -> io::Result<(u64, u64)>,
    ) -> Option<(u64, u64)> {
        if let Ok(sample) = read_qpc() {
            Some(sample)
        } else {
            self.reject_frame(FrameError::ClockUnavailable);
            None
        }
    }
}

fn action_contact_id_from_source(source: OperationSource) -> Option<u64> {
    match source {
        OperationSource::Physical => None,
        OperationSource::Contact { connection_id, .. } => Some(connection_id),
    }
}

fn wheel_detent(direction: WheelDirection) -> (i16, WheelAxis) {
    match direction {
        WheelDirection::Up => (1, WheelAxis::Vertical),
        WheelDirection::Down => (-1, WheelAxis::Vertical),
        WheelDirection::Left => (-1, WheelAxis::Horizontal),
        WheelDirection::Right => (1, WheelAxis::Horizontal),
    }
}
