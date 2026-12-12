#![allow(
    unsafe_code,
    reason = "The worker waits on Win32 events and owns the delivery mutex."
)]

mod admission;
mod frames;
mod native_delivery;

use frames::{FrameAction, FrameError, apply_message_with_epoch, sanitize_observation};
use native_delivery::{Delivery, GameWindow, RETRY_DELAYS_MS};

use std::io;
use std::os::windows::io::{AsRawHandle, FromRawHandle, OwnedHandle};
use std::sync::atomic::Ordering;
use std::thread;
use std::time::Duration;

use inputnext_delivery::wire::REASON_DELIVERY;
use inputnext_delivery::{
    ApplyOutcome, DeliveryReducer, HeldUpdate, Message, Operation, WheelAxis,
};
use windows_sys::Win32::Foundation::{WAIT_ABANDONED, WAIT_OBJECT_0, WAIT_TIMEOUT};
use windows_sys::Win32::System::Threading::{
    CreateMutexW, INFINITE, ReleaseMutex, WaitForMultipleObjects, WaitForSingleObject,
};
use windows_sys::Win32::UI::WindowsAndMessaging::GetDesktopWindow;

use super::super::focus::current_target_window;
use super::super::mouse_admission::{
    HELD_CHECK_INTERVAL_MS, MouseCheck, MouseCheckKind, check_mouse_admission,
};
use super::super::native::input::{send_input, send_mouse_move, send_mouse_wheel};
use super::super::native::{WakeEvents, current_qpc, is_wine, uptime_ms};
use super::{
    Control, WorkerLaunch, WorkerNotifications, WorkerOutput, WorkerStartError, bump_revoke_epoch,
    pointer_epoch_sensitive,
};
use admission::{ControlSnapshot, ObservedAuthority};

const MUTEX_WAIT_MS: u32 = 50;
const FAULT_WAIT_MS: u32 = 25;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub(super) enum TargetCheck {
    Foreground,
    Mouse(MouseCheckKind),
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
        let wake_failed = self.wakes.failure_code().is_some();
        ControlSnapshot {
            authority: ObservedAuthority {
                focus_epoch: self.focus_epoch.load(Ordering::Acquire),
                revoke_epoch: self.revoke_epoch.load(Ordering::Acquire),
                power: power_after,
            },
            accepting,
            lease_until_ms,
            lease_epoch,
            power_stable: power_before == power_after,
            wake_failed,
            reset_generation: self.reset_generation.load(Ordering::Acquire),
        }
    }
}

fn acquire_delivery_mutex(name: &str) -> Result<OwnedHandle, WorkerStartError> {
    let name: Vec<u16> = name.encode_utf16().chain([0]).collect();
    // SAFETY: the name is terminated and identifies the logon/session/desktop delivery mutex.
    let mutex = unsafe { CreateMutexW(std::ptr::null(), 0, name.as_ptr()) };
    if mutex.is_null() {
        return Err(WorkerStartError::Failed);
    }
    // SAFETY: CreateMutexW returned a new owned handle; it stays live throughout the wait.
    let owned = unsafe { OwnedHandle::from_raw_handle(mutex) };
    match unsafe { WaitForSingleObject(mutex, MUTEX_WAIT_MS) } {
        WAIT_OBJECT_0 => Ok(owned),
        // The previous owner thread exited without releasing the mutex.
        WAIT_ABANDONED => Err(WorkerStartError::Abandoned),
        WAIT_TIMEOUT => Err(WorkerStartError::Busy),
        _ => Err(WorkerStartError::Failed),
    }
}

pub(super) fn run(launch: WorkerLaunch) {
    if (launch.configuration.pointer_enabled() || launch.configuration.scroll_enabled())
        && is_wine()
    {
        // Wine's lazy desktop initialization can delay move and scroll events
        // past their deadline.
        // SAFETY: GetDesktopWindow takes no arguments and returns a borrowed window.
        unsafe { GetDesktopWindow() };
    }
    run_with_native_ports(
        launch,
        |pid, desktop, kind| match kind {
            TargetCheck::Mouse(kind) => check_mouse_admission(pid, desktop, kind),
            TargetCheck::Foreground => {
                if current_target_window(pid, desktop).is_ok_and(|target| target.is_some()) {
                    MouseCheck::Allowed
                } else {
                    MouseCheck::DeniedSession
                }
            }
        },
        send_mouse_move,
        send_mouse_wheel,
        send_input,
        current_qpc,
        uptime_ms,
    );
}

#[cfg(test)]
pub(super) fn run_with_native(
    launch: WorkerLaunch,
    target_probe: impl FnMut(u32, &[u16], TargetCheck) -> MouseCheck,
    deliver_move: impl FnMut(i32, i32) -> io::Result<()>,
    deliver: impl FnMut(Operation) -> io::Result<()>,
    read_qpc: impl Fn() -> io::Result<(u64, u64)>,
) {
    run_with_native_ports(
        launch,
        target_probe,
        deliver_move,
        |_, _| {
            Err(io::Error::new(
                io::ErrorKind::Unsupported,
                "wheel output not configured",
            ))
        },
        deliver,
        read_qpc,
        uptime_ms,
    );
}

#[allow(
    clippy::too_many_lines,
    reason = "One loop makes the ordering of revocation, native completion, and cleanup explicit."
)]
pub(super) fn run_with_native_ports(
    launch: WorkerLaunch,
    mut target_probe: impl FnMut(u32, &[u16], TargetCheck) -> MouseCheck,
    mut deliver_move: impl FnMut(i32, i32) -> io::Result<()>,
    mut deliver_wheel: impl FnMut(i16, WheelAxis) -> io::Result<()>,
    mut deliver: impl FnMut(Operation) -> io::Result<()>,
    read_qpc: impl Fn() -> io::Result<(u64, u64)>,
    read_uptime: impl Fn() -> u64,
) {
    let WorkerLaunch {
        configuration,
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
        Err(error) => {
            if error == WorkerStartError::Failed {
                control.failed.store(true, Ordering::Release);
            }
            let _ = start_sender.send(Err(error));
            return;
        }
    };
    let game = GameWindow::new(&parent_handle, parent_pid, &desktop_name);
    let reducer = DeliveryReducer::new(configuration);
    let installed_configuration = reducer.session_configuration().clone();
    let mut delivery = Delivery::new(
        reducer,
        &control,
        &notifications,
        ObservedAuthority {
            focus_epoch: control.focus_epoch.load(Ordering::Acquire),
            revoke_epoch: control.revoke_epoch.load(Ordering::Acquire),
            power: control.power.snapshot(),
        },
        &read_uptime,
    );
    if start_sender.send(Ok(installed_configuration)).is_err() {
        control.terminal.store(true, Ordering::Release);
        control.transport_drained.store(true, Ordering::Release);
    }
    let mut generation_counter = 0_u64;
    let mut grant_qpc = 0_u64;
    let mut latest_frame_qpc = None;
    let mut last_eligible = false;
    let mut next_mouse_check_ms = None;

    loop {
        // Revoke before choosing any operation. The reducer offers releases before new presses.
        delivery.apply_pending_revocations();
        if control.wakes.failure_code().is_some() && !control.failed.load(Ordering::Acquire) {
            fail_worker(&control, &notifications);
        }
        let now_ms = read_uptime();
        let control_snapshot = control.snapshot();
        let lease_until_ms = control_snapshot.lease_until_ms;
        let eligible = control_snapshot.allows_delivery(delivery.seen_authority.power, now_ms);
        if last_eligible && !eligible {
            delivery.revoke();
        }
        last_eligible = eligible;

        let terminal = control.terminal.load(Ordering::Acquire);
        if !terminal {
            delivery.ensure_contact_current(&read_qpc);
        }

        if eligible
            && delivery.reducer.generation().is_some()
            && delivery.reducer.has_inserted_mouse()
        {
            if next_mouse_check_ms.is_none_or(|deadline| read_uptime() >= deadline) {
                delivery.recheck_held_mouse(
                    || game.check(TargetCheck::Mouse(MouseCheckKind::Held), &mut target_probe),
                    &read_qpc,
                );
                next_mouse_check_ms = Some(read_uptime().saturating_add(HELD_CHECK_INTERVAL_MS));
            }
        } else {
            next_mouse_check_ms = None;
        }

        if terminal {
            delivery.revoke();
            while let Ok(frame) = receiver.try_recv() {
                control.message_dequeued(&frame.message);
            }
        } else if eligible
            && delivery.reducer.generation().is_none()
            && !delivery.reducer.has_inserted_targets()
        {
            if let Ok((now_qpc, _)) = read_qpc() {
                let admission = control.snapshot();
                if !admission.is_current(delivery.seen_authority, read_uptime()) {
                    continue;
                }
                if let Some(generation) = generation_counter.checked_add(1) {
                    if matches!(
                        delivery.reducer.apply(&Message::Grant { generation }),
                        Ok(ApplyOutcome::Applied)
                    ) {
                        generation_counter = generation;
                        grant_qpc = now_qpc;
                        latest_frame_qpc = None;
                        if !emit(&notifications, Message::Grant { generation }) {
                            fail_worker(&control, &notifications);
                            delivery.revoke();
                        }
                    }
                } else {
                    fail_worker(&control, &notifications);
                }
            } else {
                fail_worker(&control, &notifications);
            }
        }

        let retry_pending = delivery.retry.should_wait(read_uptime(), &delivery.reducer);
        let retry_holds_frame_queue = retry_pending && delivery.reducer.has_pending_plan();
        if !retry_pending {
            match delivery.reducer.next_action() {
                Ok(Some(action)) => {
                    let delivered_mouse_down = delivery.deliver_action(
                        action,
                        latest_frame_qpc,
                        |kind| game.check(kind, &mut target_probe),
                        &mut deliver,
                        &mut deliver_wheel,
                        &read_qpc,
                    );
                    if delivered_mouse_down {
                        next_mouse_check_ms =
                            Some(read_uptime().saturating_add(HELD_CHECK_INTERVAL_MS));
                    }
                    continue;
                }
                Ok(None) => {}
                Err(_) => delivery.fail_and_revoke(),
            }
        }

        if !terminal && control.terminal.load(Ordering::Acquire) {
            continue;
        }
        if terminal {
            if !delivery.reducer.has_inserted_targets()
                && control.transport_drained.load(Ordering::Acquire)
            {
                // SAFETY: this same thread acquired the mutex and all successful downs are released.
                unsafe { ReleaseMutex(mutex.as_raw_handle()) };
                drop(mutex);
                let _ = notifications.publish(WorkerOutput::Settled);
                return;
            }
        } else if !retry_holds_frame_queue && let Ok(frame) = receiver.try_recv() {
            control.message_dequeued(&frame.message);
            let mut message = frame.message;
            if let Some((generation, sequence)) = super::message_generation_sequence(&message)
                && !delivery.reducer.is_current_frame(generation, sequence)
            {
                continue;
            }
            let has_pointer_effects = pointer_epoch_sensitive(&message);
            let contact_epoch_current =
                !has_pointer_effects || control.pointer_epoch_is_current(frame.pointer_epoch);
            if has_pointer_effects
                && !contact_epoch_current
                && !matches!(message, Message::Observation(_))
            {
                continue;
            }
            let sanitized = match sanitize_observation(
                &mut message,
                grant_qpc,
                delivery.reducer.generation(),
                contact_epoch_current,
                retry_pending,
                delivery.reducer.session_configuration(),
                &read_qpc,
            ) {
                Ok(sanitized) => sanitized,
                Err(error) => {
                    delivery.reject_frame(error);
                    continue;
                }
            };
            if sanitized.discard_effects
                && let Message::Observation(observation) = &message
            {
                if delivery.reducer.discard_observation(observation).is_err() {
                    delivery.fail_and_revoke();
                }
                continue;
            }
            let frame_result = if let Message::Observation(observation) = &message {
                let observation = *observation;
                match delivery.reducer.apply(&Message::Observation(observation)) {
                    Ok(ApplyOutcome::Applied) => {
                        if (observation.held != HeldUpdate::Unchanged
                            || observation.wheel_edges != 0)
                            && observation.captured_qpc != 0
                        {
                            latest_frame_qpc = Some(observation.captured_qpc);
                        }
                        if observation.held == HeldUpdate::DropTouch {
                            delivery.clear_contact_context(observation.connection_id);
                        }
                        if observation.gesture.is_some() {
                            delivery.observe_contact(observation, frame.pointer_epoch);
                        }
                        Ok(None)
                    }
                    Ok(_) => Ok(None),
                    Err(_) => Err(FrameError::Rejected),
                }
            } else {
                apply_message_with_epoch(
                    &mut delivery.reducer,
                    &message,
                    grant_qpc,
                    &mut latest_frame_qpc,
                    frame.pointer_epoch,
                    &read_qpc,
                )
            };
            match frame_result {
                Ok(Some(FrameAction::PointerMove(_) | FrameAction::Scroll(_))) if retry_pending => {
                }
                Ok(Some(FrameAction::DragDown(action))) if retry_pending => {
                    delivery.complete_drag_operation(action.operation.id, false);
                }
                Ok(Some(FrameAction::PointerMove(pointer_move))) => {
                    delivery.deliver_pointer_move(
                        pointer_move,
                        frame.pointer_epoch,
                        |kind| game.check(kind, &mut target_probe),
                        &mut deliver_move,
                        &read_qpc,
                    );
                }
                Ok(Some(FrameAction::Scroll(action))) => {
                    delivery.deliver_scroll(
                        action,
                        |kind| game.check(kind, &mut target_probe),
                        &mut deliver_wheel,
                        &read_qpc,
                    );
                }
                Ok(Some(FrameAction::DragDown(action))) => {
                    if delivery.deliver_drag_begin(
                        action,
                        |kind| game.check(kind, &mut target_probe),
                        &mut deliver,
                        &read_qpc,
                    ) {
                        next_mouse_check_ms =
                            Some(read_uptime().saturating_add(HELD_CHECK_INTERVAL_MS));
                    }
                }
                Ok(Some(FrameAction::ClearContact(connection_id))) => {
                    delivery.clear_contact_context(connection_id);
                }
                Ok(None) => {}
                Err(error) => delivery.reject_frame(error),
            }
            continue;
        }

        let current_power = control.power.snapshot();
        let lease_is_current = current_power == delivery.seen_authority.power
            && !current_power.suspended
            && control.lease_epoch.load(Ordering::Acquire) == current_power.epoch;
        let deadline = [
            (retry_pending && (!terminal || delivery.reducer.has_inserted_targets()))
                .then(|| delivery.retry.deadline_ms())
                .flatten(),
            (!terminal && eligible && lease_is_current).then_some(lease_until_ms),
            (eligible && delivery.reducer.has_inserted_mouse())
                .then_some(next_mouse_check_ms)
                .flatten(),
        ]
        .into_iter()
        .flatten()
        .min();
        let timeout_ms = deadline.map_or(INFINITE, |deadline| {
            u32::try_from(deadline.saturating_sub(read_uptime()))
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

pub(super) fn emit(output: &WorkerNotifications, message: Message) -> bool {
    output.publish(WorkerOutput::Message(message))
}

pub(super) fn emit_delivery_error(output: &WorkerNotifications, native_error: u32) -> bool {
    emit(
        output,
        Message::Error {
            reason: REASON_DELIVERY,
            native_error,
        },
    )
}

pub(super) fn fail_worker(control: &Control, notifications: &WorkerNotifications) {
    control.failed.store(true, Ordering::Release);
    control.terminal.store(true, Ordering::Release);
    bump_revoke_epoch(control);
    notifications.notify();
}

#[cfg(test)]
mod tests;
