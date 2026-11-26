#![allow(
    unsafe_code,
    reason = "The worker waits on Win32 events and owns the delivery mutex."
)]

use std::io;
use std::os::windows::io::{AsRawHandle, FromRawHandle, OwnedHandle};
use std::sync::atomic::Ordering;
use std::thread;
use std::time::Duration;

use inputnext_keyboard::wire::REASON_DELIVERY;
use inputnext_keyboard::{ApplyOutcome, DeliveryReducer, Direction, KeyCode, Message, Operation};
use windows_sys::Win32::Foundation::{WAIT_ABANDONED, WAIT_OBJECT_0, WAIT_TIMEOUT};
use windows_sys::Win32::System::Threading::{
    CreateMutexW, INFINITE, ReleaseMutex, WaitForMultipleObjects, WaitForSingleObject,
};

use super::super::focus::current_target_window;
use super::super::native::{WakeEvents, current_qpc, qpc_is_fresh, send_input, uptime_ms};
use super::super::power::PowerSnapshot;
use super::{
    Control, WorkerLaunch, WorkerNotifications, WorkerOutput, WorkerStart, bump_revoke_epoch,
};

const ACTIVITY_MAX_AGE_MS: u64 = 250;
const MUTEX_WAIT_MS: u32 = 50;
const FAULT_WAIT_MS: u32 = 25;
const RETRY_DELAYS_MS: [u64; 4] = [4, 16, 64, 250];

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
struct ControlSnapshot {
    accepting: bool,
    lease_until_ms: u64,
    lease_epoch: u64,
    power: PowerSnapshot,
    power_stable: bool,
    wake_failed: bool,
    focus_epoch: u64,
    revoke_epoch: u64,
    reset_generation: u64,
}

impl Control {
    fn snapshot(&self) -> ControlSnapshot {
        let power_before = self.power.snapshot();
        let accepting = self.eligible.load(Ordering::Acquire)
            && !self.terminal.load(Ordering::Acquire)
            && !self.failed.load(Ordering::Acquire);
        let lease_epoch = self.lease_epoch.load(Ordering::Acquire);
        let lease_until_ms = self.lease_until_ms.load(Ordering::Acquire);
        let power_after = self.power.snapshot();
        ControlSnapshot {
            accepting,
            lease_until_ms,
            lease_epoch,
            power: power_after,
            power_stable: power_before == power_after,
            wake_failed: self.wakes.failure_code().is_some(),
            focus_epoch: self.focus_epoch.load(Ordering::Acquire),
            revoke_epoch: self.revoke_epoch.load(Ordering::Acquire),
            reset_generation: self.reset_generation.load(Ordering::Acquire),
        }
    }
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
struct DownAdmission {
    selected_generation: Option<u64>,
    current_generation: Option<u64>,
    seen_focus_epoch: u64,
    seen_revoke_epoch: u64,
    seen_power: PowerSnapshot,
    before: ControlSnapshot,
    after: ControlSnapshot,
    now_ms: u64,
    native_checks_passed: bool,
}

#[derive(Debug, Default)]
struct RetryState {
    first_failed_release: Option<KeyCode>,
    deadline_ms: Option<u64>,
    delay_index: usize,
}

impl RetryState {
    fn should_wait(&mut self, now_ms: u64, reducer: &DeliveryReducer) -> bool {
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
            .and_then(|_| reducer.next_release_key());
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

    fn failed_release(&mut self, key: KeyCode) {
        if self.first_failed_release.is_none() {
            self.first_failed_release = Some(key);
        }
    }

    fn failed_down(&mut self, has_release_debt: bool, now_ms: u64) {
        self.first_failed_release = None;
        if !has_release_debt {
            self.start_delay(now_ms);
        }
    }

    fn clear_after_cleanup(&mut self) {
        *self = Self::default();
    }

    fn deadline_ms(&self) -> Option<u64> {
        self.deadline_ms
    }

    fn start_delay(&mut self, now_ms: u64) {
        self.deadline_ms = Some(now_ms.saturating_add(RETRY_DELAYS_MS[self.delay_index]));
        self.delay_index = (self.delay_index + 1).min(RETRY_DELAYS_MS.len() - 1);
    }
}

fn acquire_delivery_mutex(name: &str) -> Result<OwnedHandle, WorkerStart> {
    let name: Vec<u16> = name.encode_utf16().chain([0]).collect();
    // SAFETY: the name is terminated and identifies the logon/session/desktop delivery mutex.
    let mutex = unsafe { CreateMutexW(std::ptr::null(), 0, name.as_ptr()) };
    if mutex.is_null() {
        return Err(WorkerStart::Failed);
    }
    // SAFETY: CreateMutexW returned a new owned handle; it stays live throughout the wait.
    let owned = unsafe { OwnedHandle::from_raw_handle(mutex) };
    match unsafe { WaitForSingleObject(mutex, MUTEX_WAIT_MS) } {
        WAIT_OBJECT_0 => Ok(owned),
        // Thread exit leaves the mutex abandoned if a peer still holds a handle.
        WAIT_ABANDONED => Err(WorkerStart::Abandoned),
        WAIT_TIMEOUT => Err(WorkerStart::Busy),
        _ => Err(WorkerStart::Failed),
    }
}

pub(super) fn run(launch: WorkerLaunch) {
    run_with_native(
        launch,
        |pid, desktop| current_target_window(pid, desktop).is_ok_and(|target| target.is_some()),
        send_input,
    );
}

#[allow(
    clippy::too_many_lines,
    reason = "This single owner thread keeps priority revocation, frame reconciliation, native completion, and cleanup ordering visible in one loop."
)]
pub(super) fn run_with_native(
    launch: WorkerLaunch,
    mut target_is_current: impl FnMut(u32, &[u16]) -> bool,
    mut deliver: impl FnMut(Operation) -> io::Result<()>,
) {
    let WorkerLaunch {
        routes,
        mutex_name,
        parent_pid,
        parent_handle,
        desktop_name,
        receiver,
        start_sender,
        notifications,
        control,
    } = launch;
    let mutex = match acquire_delivery_mutex(&mutex_name) {
        Ok(mutex) => mutex,
        Err(start) => {
            if start == WorkerStart::Failed {
                control.failed.store(true, Ordering::Release);
            }
            let _ = start_sender.send(start);
            return;
        }
    };
    if start_sender.send(WorkerStart::Acquired).is_err() {
        control.terminal.store(true, Ordering::Release);
        control.transport_drained.store(true, Ordering::Release);
    }

    let mut reducer = DeliveryReducer::new(routes);
    let mut generation_counter = 0_u64;
    let mut grant_qpc = 0_u64;
    let mut latest_frame_qpc = None;
    let mut seen_revoke_epoch = control.revoke_epoch.load(Ordering::Acquire);
    let mut seen_focus_epoch = control.focus_epoch.load(Ordering::Acquire);
    let mut seen_power = control.power.snapshot();
    let mut last_eligible = false;
    let mut retry = RetryState::default();
    let mut failure_reported = false;

    loop {
        apply_pending_revocations(
            &mut reducer,
            &notifications,
            &control,
            &mut seen_focus_epoch,
            &mut seen_revoke_epoch,
            &mut seen_power,
        );

        if control.wakes.failure_code().is_some() && !control.failed.load(Ordering::Acquire) {
            fail_worker(&control, &notifications);
        }
        let now_ms = uptime_ms();
        let control_snapshot = control.snapshot();
        let lease_until_ms = control_snapshot.lease_until_ms;
        let eligible = snapshot_allows_delivery(control_snapshot, seen_power, now_ms);
        if last_eligible && !eligible {
            revoke_current(&mut reducer, &notifications, &control);
        }
        last_eligible = eligible;

        let terminal = control.terminal.load(Ordering::Acquire);
        if terminal {
            if let Some(generation) = reducer.generation() {
                revoke_current_generation(&mut reducer, generation, &notifications, &control);
            }
            while receiver.try_recv().is_ok() {}
        } else if eligible && reducer.generation().is_none() && !reducer.has_inserted_keys() {
            if let Ok((now_qpc, _)) = current_qpc() {
                let admission = control.snapshot();
                if admission.focus_epoch != seen_focus_epoch
                    || admission.revoke_epoch != seen_revoke_epoch
                    || !snapshot_allows_delivery(admission, seen_power, uptime_ms())
                {
                    continue;
                }
                if let Some(generation) = generation_counter.checked_add(1) {
                    if matches!(
                        reducer.apply(&Message::Grant { generation }),
                        Ok(ApplyOutcome::Applied)
                    ) {
                        generation_counter = generation;
                        grant_qpc = now_qpc;
                        latest_frame_qpc = None;
                        if !emit(&notifications, Message::Grant { generation }) {
                            fail_worker(&control, &notifications);
                            revoke_current(&mut reducer, &notifications, &control);
                        }
                    }
                } else {
                    fail_worker(&control, &notifications);
                }
            } else {
                fail_worker(&control, &notifications);
            }
        }

        let selected_generation = reducer.generation();
        let now_ms = uptime_ms();
        let retry_pending = retry.should_wait(now_ms, &reducer);
        let operation = if retry_pending {
            None
        } else if let Ok(operation) = reducer.next_operation() {
            operation
        } else {
            fail_worker(&control, &notifications);
            revoke_current(&mut reducer, &notifications, &control);
            None
        };
        if let Some(operation) = operation {
            if operation.direction == Direction::Down {
                // Recheck delivery authority before inserting a key-down.
                apply_pending_revocations(
                    &mut reducer,
                    &notifications,
                    &control,
                    &mut seen_focus_epoch,
                    &mut seen_revoke_epoch,
                    &mut seen_power,
                );

                let before_probe_ms = uptime_ms();
                let before = control.snapshot();
                let pre_probe_admitted = selected_generation.is_some()
                    && selected_generation == reducer.generation()
                    && before.focus_epoch == seen_focus_epoch
                    && before.revoke_epoch == seen_revoke_epoch
                    && snapshot_allows_delivery(before, seen_power, before_probe_ms)
                    && selected_generation
                        .is_some_and(|generation| before.reset_generation != generation);
                if !pre_probe_admitted {
                    let _ = reducer.complete_operation(operation.id, false);
                    continue;
                }

                let parent_alive = parent_is_alive(&parent_handle);
                let target_confirmed = target_is_current(parent_pid, &desktop_name);
                let qpc_fresh = latest_frame_qpc
                    .and_then(|captured| current_qpc().ok().map(|now| (captured, now)))
                    .is_some_and(|(captured, (now, frequency))| {
                        qpc_is_fresh(captured, now, frequency, ACTIVITY_MAX_AGE_MS)
                    });
                let admission = DownAdmission {
                    selected_generation,
                    current_generation: reducer.generation(),
                    seen_focus_epoch,
                    seen_revoke_epoch,
                    seen_power,
                    before,
                    after: control.snapshot(),
                    now_ms: uptime_ms(),
                    native_checks_passed: qpc_fresh && parent_alive && target_confirmed,
                };
                if !down_is_admitted(admission) {
                    let _ = reducer.complete_operation(operation.id, false);
                    let now_ms = uptime_ms();
                    if down_should_revoke_generation(DownAdmission {
                        after: control.snapshot(),
                        now_ms,
                        ..admission
                    }) {
                        revoke_current(&mut reducer, &notifications, &control);
                    }
                    continue;
                }
            }

            let result = deliver(operation);
            let succeeded = result.is_ok();
            if reducer.complete_operation(operation.id, succeeded).is_err() {
                fail_worker(&control, &notifications);
            }
            if succeeded {
                if failure_reported
                    && (operation.direction == Direction::Down || !reducer.has_inserted_keys())
                {
                    retry.clear_after_cleanup();
                    failure_reported = false;
                }
            } else {
                if !failure_reported {
                    let native_error = result
                        .err()
                        .and_then(|error| error.raw_os_error())
                        .unwrap_or_default()
                        .cast_unsigned();
                    if !emit_delivery_error(&notifications, native_error) {
                        fail_worker(&control, &notifications);
                    }
                    failure_reported = true;
                }
                revoke_current(&mut reducer, &notifications, &control);
                match operation.direction {
                    Direction::Up => retry.failed_release(operation.key),
                    Direction::Down => {
                        retry.failed_down(reducer.has_inserted_keys(), uptime_ms());
                    }
                }
            }
            continue;
        }

        if !terminal && control.terminal.load(Ordering::Acquire) {
            continue;
        }
        if terminal {
            if !reducer.has_inserted_keys() && control.transport_drained.load(Ordering::Acquire) {
                // SAFETY: this same thread acquired the mutex and all successful downs are released.
                unsafe { ReleaseMutex(mutex.as_raw_handle()) };
                drop(mutex);
                let _ = notifications.publish(WorkerOutput::Settled);
                return;
            }
        } else if let Ok(message) = receiver.try_recv() {
            if !apply_message(&mut reducer, &message, grant_qpc, &mut latest_frame_qpc) {
                if !emit_delivery_error(&notifications, 0) {
                    fail_worker(&control, &notifications);
                }
                revoke_current(&mut reducer, &notifications, &control);
            }
            continue;
        }

        let current_power = control.power.snapshot();
        let lease_is_current = current_power == seen_power
            && !current_power.suspended
            && control.lease_epoch.load(Ordering::Acquire) == current_power.epoch;
        let deadline = [
            (retry_pending && (!terminal || reducer.has_inserted_keys()))
                .then(|| retry.deadline_ms())
                .flatten(),
            (!terminal && eligible && lease_is_current).then_some(lease_until_ms),
        ]
        .into_iter()
        .flatten()
        .min();
        let timeout_ms = deadline.map_or(INFINITE, |deadline| {
            u32::try_from(deadline.saturating_sub(uptime_ms()))
                .unwrap_or(INFINITE)
                .min(INFINITE - 1)
        });
        if !wait_for_delivery(&control.wakes, timeout_ms) {
            if !control.failed.load(Ordering::Acquire) {
                fail_worker(&control, &notifications);
            }
            // An unexpected wait failure still leaves this thread responsible for releases.
            thread::sleep(Duration::from_millis(RETRY_DELAYS_MS[0]));
        }
    }
}

fn wait_for_delivery(wakes: &WakeEvents, timeout_ms: u32) -> bool {
    let delivery = wakes.delivery();
    if wakes.failure_code().is_some() {
        // Once faulted, retry cleanup even if transport drainage can no longer signal delivery.
        // SAFETY: the borrowed event remains owned throughout the bounded wait.
        let result =
            unsafe { WaitForSingleObject(delivery.as_raw_handle(), timeout_ms.min(FAULT_WAIT_MS)) };
        return matches!(result, WAIT_OBJECT_0 | WAIT_TIMEOUT);
    }
    let handles = [delivery.as_raw_handle(), wakes.fault().as_raw_handle()];
    // SAFETY: both event handles are retained, and either event can satisfy this wait.
    let result = unsafe { WaitForMultipleObjects(2, handles.as_ptr(), 0, timeout_ms) };
    result == WAIT_TIMEOUT || (WAIT_OBJECT_0..WAIT_OBJECT_0 + 2).contains(&result)
}

fn down_is_admitted(admission: DownAdmission) -> bool {
    let Some(selected_generation) = admission.selected_generation else {
        return false;
    };
    admission.current_generation == Some(selected_generation)
        && admission.before == admission.after
        && admission.before.focus_epoch == admission.seen_focus_epoch
        && admission.before.revoke_epoch == admission.seen_revoke_epoch
        && snapshot_allows_delivery(admission.before, admission.seen_power, admission.now_ms)
        && admission.before.reset_generation != selected_generation
        && admission.native_checks_passed
}

fn snapshot_allows_delivery(
    snapshot: ControlSnapshot,
    seen_power: PowerSnapshot,
    now_ms: u64,
) -> bool {
    snapshot.accepting
        && snapshot.power_stable
        && !snapshot.wake_failed
        && snapshot.power == seen_power
        && !snapshot.power.suspended
        && snapshot.lease_epoch == snapshot.power.epoch
        && snapshot.lease_until_ms > now_ms
}

fn down_should_revoke_generation(admission: DownAdmission) -> bool {
    let Some(selected_generation) = admission.selected_generation else {
        return false;
    };
    admission.current_generation == Some(selected_generation)
        && (admission.after.focus_epoch != admission.seen_focus_epoch
            || admission.after.revoke_epoch != admission.seen_revoke_epoch
            || !snapshot_allows_delivery(admission.after, admission.seen_power, admission.now_ms)
            || admission.after.reset_generation == selected_generation
            || !admission.native_checks_passed)
}

fn apply_message(
    reducer: &mut DeliveryReducer,
    message: &Message,
    grant_qpc: u64,
    latest_frame_qpc: &mut Option<u64>,
) -> bool {
    let (generation, captured_qpc) = match message {
        Message::Baseline {
            generation,
            captured_qpc,
            ..
        }
        | Message::Activity {
            generation,
            captured_qpc,
            ..
        } => (*generation, Some(*captured_qpc)),
        Message::Retire { generation, .. } | Message::TouchLost { generation, .. } => {
            (*generation, None)
        }
        Message::Close
        | Message::Reset { .. }
        | Message::Grant { .. }
        | Message::Revoke { .. }
        | Message::Hello { .. }
        | Message::Ready { .. }
        | Message::Error { .. }
        | Message::Ping { .. }
        | Message::Pong { .. } => return false,
    };
    if reducer.generation() != Some(generation) {
        return true;
    }
    if let Some(captured_qpc) = captured_qpc {
        let Ok((now, frequency)) = current_qpc() else {
            return false;
        };
        if (matches!(message, Message::Baseline { .. }) && captured_qpc < grant_qpc)
            || !qpc_is_fresh(captured_qpc, now, frequency, ACTIVITY_MAX_AGE_MS)
        {
            return false;
        }
    }
    apply_reducer(reducer, message, captured_qpc, latest_frame_qpc)
}

fn apply_reducer(
    reducer: &mut DeliveryReducer,
    message: &Message,
    captured_qpc: Option<u64>,
    latest_frame_qpc: &mut Option<u64>,
) -> bool {
    match reducer.apply(message) {
        Ok(ApplyOutcome::Applied) => {
            if let Some(captured_qpc) = captured_qpc {
                *latest_frame_qpc = Some(captured_qpc);
            }
            true
        }
        Ok(ApplyOutcome::IgnoredStaleGeneration | ApplyOutcome::IgnoredStaleSequence) => true,
        Err(_) => false,
    }
}

fn apply_pending_revocations(
    reducer: &mut DeliveryReducer,
    notifications: &WorkerNotifications,
    control: &Control,
    seen_focus_epoch: &mut u64,
    seen_revoke_epoch: &mut u64,
    seen_power: &mut PowerSnapshot,
) {
    let revoke_epoch = control.revoke_epoch.load(Ordering::Acquire);
    let focus_epoch = control.focus_epoch.load(Ordering::Acquire);
    let reset_generation = control.reset_generation.swap(0, Ordering::AcqRel);
    let power = control.power.snapshot();
    let should_revoke = focus_epoch != *seen_focus_epoch
        || revoke_epoch != *seen_revoke_epoch
        || power != *seen_power
        || reducer.generation() == Some(reset_generation);
    *seen_focus_epoch = focus_epoch;
    *seen_revoke_epoch = revoke_epoch;
    *seen_power = power;
    if should_revoke {
        revoke_current(reducer, notifications, control);
    }
}

fn revoke_current(reducer: &mut DeliveryReducer, output: &WorkerNotifications, control: &Control) {
    if let Some(generation) = reducer.generation() {
        revoke_current_generation(reducer, generation, output, control);
    }
}

fn revoke_current_generation(
    reducer: &mut DeliveryReducer,
    generation: u64,
    output: &WorkerNotifications,
    control: &Control,
) {
    let _ = reducer.apply(&Message::Revoke { generation });
    if !emit(output, Message::Revoke { generation }) {
        fail_worker(control, output);
    }
}

fn emit(output: &WorkerNotifications, message: Message) -> bool {
    output.publish(WorkerOutput::Message(message))
}

fn emit_delivery_error(output: &WorkerNotifications, native_error: u32) -> bool {
    emit(
        output,
        Message::Error {
            reason: REASON_DELIVERY,
            native_error,
        },
    )
}

fn fail_worker(control: &Control, notifications: &WorkerNotifications) {
    control.failed.store(true, Ordering::Release);
    control.terminal.store(true, Ordering::Release);
    bump_revoke_epoch(control);
    notifications.notify();
}

fn parent_is_alive(process: &OwnedHandle) -> bool {
    // SAFETY: the retained handle has PROCESS_SYNCHRONIZE access and remains owned by this thread.
    unsafe { WaitForSingleObject(process.as_raw_handle().cast(), 0) == WAIT_TIMEOUT }
}

#[cfg(test)]
mod tests;
