use std::cell::Cell;
use std::io;
use std::sync::Arc;
use std::sync::atomic::{AtomicU64, AtomicUsize, Ordering};
use std::sync::mpsc::{TrySendError, sync_channel};

use super::super::worker::{self, TargetCheck};
use super::{
    WORKER_TEST_TIMEOUT, configuration, recv_message, start_input_worker_with_configuration,
    submit_held, submit_wheel_edges,
};
use crate::windows::mouse_admission::{MouseCheck, MouseCheckKind};
use crate::windows::native::{WakeEvents, current_qpc};
use crate::windows::power::PowerState;
use inputnext_delivery::{
    Action, BindingKind, Direction, DragPhase, KeyCode, Message, MouseButton, SessionConfiguration,
    Target, WheelAxis, WheelDirection,
};

fn left_mouse() -> Target {
    match MouseButton::from_id(1) {
        Some(button) => Target::Mouse(button),
        None => panic!("left mouse button id must be valid"),
    }
}

fn test_key() -> Target {
    match KeyCode::new(0x1e) {
        Ok(key) => Target::Key(key),
        Err(error) => panic!("invalid test key: {}", error.id),
    }
}

fn tap_lmb_configuration(physical: &[&[Action]], drag: bool) -> SessionConfiguration {
    configuration(
        physical,
        &[(BindingKind::Tap, &[Action::Held(left_mouse())])],
        true,
        false,
        drag,
    )
}

fn register_pointer_owner(worker: &super::super::DeliveryWorker, qpc: u64) {
    assert!(worker.try_submit_frame(Message::Baseline {
        generation: 1,
        sequence: 1,
        connection_id: 1,
        captured_qpc: qpc,
    }));
    assert!(worker.try_submit_frame(Message::PointerReady {
        generation: 1,
        sequence: 2,
        connection_id: 1,
        captured_qpc: qpc,
    }));
}

#[test]
fn denied_session_during_expired_swipe_wheel_probe_releases_independent_key()
-> Result<(), Box<dyn std::error::Error>> {
    const QPC: u64 = 10_000;
    let power = Arc::new(PowerState::default());
    let wakes = Arc::new(WakeEvents::new()?);
    let clock = Arc::new(AtomicU64::new(QPC));
    let worker_clock = Arc::clone(&clock);
    let (called, operations) = sync_channel(4);
    let (wheel_called, wheels) = sync_channel(1);
    let (blocked, entered) = sync_channel(1);
    let (resume, resumed) = sync_channel(1);
    let wheel = [Action::Wheel(WheelDirection::Right)];
    let configuration = configuration(
        &[&[Action::Held(test_key())]],
        &[(BindingKind::SwipeRight, &wheel)],
        true,
        false,
        false,
    );
    let worker =
        start_input_worker_with_configuration(configuration, &power, &wakes, move |launch| {
            worker::run_with_native_ports(
                launch,
                move |_, _, check| match check {
                    TargetCheck::Mouse(MouseCheckKind::NewDown) => {
                        blocked.try_send(()).ok();
                        let _ = resumed.recv_timeout(WORKER_TEST_TIMEOUT);
                        MouseCheck::DeniedSession
                    }
                    TargetCheck::Mouse(MouseCheckKind::Held) | TargetCheck::Foreground => {
                        MouseCheck::Allowed
                    }
                },
                |_, _| Ok(()),
                move |steps, axis| {
                    wheel_called
                        .try_send((steps, axis))
                        .map_err(io::Error::other)
                },
                move |operation| called.send(operation).map_err(io::Error::other),
                || Ok((worker_clock.load(Ordering::Acquire), 1_000)),
                crate::windows::native::uptime_ms,
            );
        })?;

    worker.check(move |worker| {
        register_pointer_owner(worker, QPC);
        submit_held(worker, 3, 1, QPC);
        let key_down = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(
            (key_down.target, key_down.direction),
            (test_key(), Direction::Down)
        );

        super::submit_gesture(worker, 4, BindingKind::SwipeRight, 0, QPC);
        entered.recv_timeout(WORKER_TEST_TIMEOUT)?;
        clock.store(QPC + 251, Ordering::Release);
        resume.try_send(())?;

        assert_eq!(recv_message(worker), Message::Revoke { generation: 1 });
        let key_up = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(
            (key_up.target, key_up.direction),
            (test_key(), Direction::Up)
        );
        assert!(operations.try_recv().is_err());
        assert!(wheels.try_recv().is_err());
        assert!(!worker.failed());
        Ok(())
    })?;
    Ok(())
}

#[test]
fn a_physical_wheel_pulse_does_not_need_pointer_readiness_or_suppress_a_held_mouse()
-> Result<(), Box<dyn std::error::Error>> {
    let power = Arc::new(PowerState::default());
    let wakes = Arc::new(WakeEvents::new()?);
    let (called, operations) = sync_channel(4);
    let (wheel_called, wheels) = sync_channel(1);
    let probes = Arc::new(AtomicUsize::new(0));
    let worker_probes = Arc::clone(&probes);
    let configuration = configuration(
        &[
            &[Action::Held(left_mouse())],
            &[Action::Wheel(WheelDirection::Up)],
        ],
        &[],
        false,
        false,
        false,
    );
    let worker =
        start_input_worker_with_configuration(configuration, &power, &wakes, move |launch| {
            worker::run_with_native_ports(
                launch,
                move |_, _, kind| match kind {
                    TargetCheck::Mouse(MouseCheckKind::NewDown) => {
                        if worker_probes.fetch_add(1, Ordering::Relaxed) == 0 {
                            MouseCheck::Allowed
                        } else {
                            MouseCheck::DeniedLocally
                        }
                    }
                    TargetCheck::Mouse(MouseCheckKind::Held) => MouseCheck::Allowed,
                    TargetCheck::Foreground => panic!("mouse operations use the mouse probe"),
                },
                |_, _| Ok(()),
                move |steps, axis| match wheel_called.try_send((steps, axis)) {
                    Ok(()) | Err(TrySendError::Disconnected(_)) => Ok(()),
                    Err(error) => Err(io::Error::other(error)),
                },
                move |operation| match called.try_send(operation) {
                    Ok(()) | Err(TrySendError::Disconnected(_)) => Ok(()),
                    Err(error) => Err(io::Error::other(error)),
                },
                current_qpc,
                crate::windows::native::uptime_ms,
            );
        })?;

    worker.check(move |worker| {
        let (qpc, _) = current_qpc()?;
        assert!(worker.try_submit_frame(Message::Baseline {
            generation: 1,
            sequence: 1,
            connection_id: 1,
            captured_qpc: qpc,
        }));
        submit_held(worker, 2, 1, qpc);
        let down = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(
            (down.target, down.direction),
            (left_mouse(), Direction::Down)
        );

        submit_wheel_edges(worker, 3, 2, qpc);
        // FIFO ensures the rejected wheel observation runs before neutralizing the physical hold.
        submit_held(worker, 4, 0, qpc);
        let up = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!((up.target, up.direction), (left_mouse(), Direction::Up));
        assert!(operations.try_recv().is_err());
        assert!(wheels.try_recv().is_err());
        assert_eq!(probes.load(Ordering::Relaxed), 2);
        Ok(())
    })?;
    Ok(())
}

#[test]
fn two_finger_scroll_uses_a_fresh_mouse_newdown_probe_and_signed_steps()
-> Result<(), Box<dyn std::error::Error>> {
    const QPC: u64 = 1_000;
    let power = Arc::new(PowerState::default());
    let wakes = Arc::new(WakeEvents::new()?);
    let (wheel_called, wheels) = sync_channel(1);
    let worker = start_input_worker_with_configuration(
        configuration(&[], &[], true, true, false),
        &power,
        &wakes,
        move |launch| {
            worker::run_with_native_ports(
                launch,
                |_, _, kind| {
                    assert_eq!(kind, TargetCheck::Mouse(MouseCheckKind::NewDown));
                    MouseCheck::Allowed
                },
                |_, _| Ok(()),
                move |steps, axis| match wheel_called.try_send((steps, axis)) {
                    Ok(()) | Err(TrySendError::Disconnected(_)) => Ok(()),
                    Err(error) => Err(io::Error::other(error)),
                },
                |_| Ok(()),
                || Ok((QPC, 1_000)),
                crate::windows::native::uptime_ms,
            );
        },
    )?;
    worker.check(move |worker| {
        register_pointer_owner(worker, QPC);
        assert!(worker.try_submit_frame(Message::Scroll {
            generation: 1,
            sequence: 3,
            connection_id: 1,
            captured_qpc: QPC,
            steps: -3,
            axis: WheelAxis::Horizontal,
        }));
        assert_eq!(
            wheels.recv_timeout(WORKER_TEST_TIMEOUT)?,
            (-3, WheelAxis::Horizontal)
        );
        assert!(worker.try_recv_output().is_none());
        Ok(())
    })?;
    Ok(())
}

#[test]
fn focus_loss_during_drag_down_releases_the_unowned_native_down()
-> Result<(), Box<dyn std::error::Error>> {
    let power = Arc::new(PowerState::default());
    let wakes = Arc::new(WakeEvents::new()?);
    let (called, operations) = sync_channel(8);
    let (probing, probe_entered) = sync_channel(1);
    let (resume, probe_resume) = sync_channel(1);
    let worker = start_input_worker_with_configuration(
        tap_lmb_configuration(&[], true),
        &power,
        &wakes,
        move |launch| {
            let mut operation_count = 0;
            worker::run_with_native_ports(
                launch,
                |_, _, _| MouseCheck::Allowed,
                |_, _| Ok(()),
                |_, _| Ok(()),
                move |operation| {
                    called.send(operation).map_err(io::Error::other)?;
                    if operation_count == 2 {
                        probing.try_send(()).map_err(io::Error::other)?;
                        probe_resume.recv().map_err(io::Error::other)?;
                    }
                    operation_count += 1;
                    Ok(())
                },
                current_qpc,
                crate::windows::native::uptime_ms,
            );
        },
    )?;
    worker.check(move |worker| {
        let (tap_qpc, _) = current_qpc()?;
        register_pointer_owner(worker, tap_qpc);
        super::submit_gesture(worker, 3, BindingKind::Tap, 0x1234, tap_qpc);
        for direction in [Direction::Down, Direction::Up] {
            let operation = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
            assert_eq!(
                (operation.target, operation.direction),
                (left_mouse(), direction)
            );
        }

        let (begin_qpc, _) = current_qpc()?;
        assert!(worker.try_submit_frame(Message::Drag {
            generation: 1,
            sequence: 4,
            connection_id: 1,
            captured_qpc: begin_qpc,
            tap_token: 0x1234,
            phase: DragPhase::Begin,
        }));
        assert_eq!(
            operations.recv_timeout(WORKER_TEST_TIMEOUT)?.direction,
            Direction::Down
        );
        probe_entered.recv_timeout(WORKER_TEST_TIMEOUT)?;
        worker.observe_focus(false, 1);
        resume.try_send(())?;

        let up = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!((up.target, up.direction), (left_mouse(), Direction::Up));
        assert!(operations.try_recv().is_err());
        Ok(())
    })?;
    Ok(())
}

#[test]
fn pointer_epoch_change_during_drag_down_releases_before_a_queued_physical_click()
-> Result<(), Box<dyn std::error::Error>> {
    const QPC: u64 = 10_000;
    const TAP_TOKEN: u64 = 99;
    let power = Arc::new(PowerState::default());
    let wakes = Arc::new(WakeEvents::new()?);
    let (called, operations) = sync_channel(8);
    let (blocked, entered) = sync_channel(1);
    let (resume, resumed) = sync_channel(1);
    let worker = start_input_worker_with_configuration(
        tap_lmb_configuration(&[&[Action::Held(left_mouse())]], true),
        &power,
        &wakes,
        move |launch| {
            let mut operation_count = 0;
            worker::run_with_native_ports(
                launch,
                |_, _, _| MouseCheck::Allowed,
                |_, _| Ok(()),
                |_, _| Ok(()),
                move |operation| {
                    called.send(operation).map_err(io::Error::other)?;
                    if operation_count == 2 {
                        blocked.try_send(()).map_err(io::Error::other)?;
                        resumed.recv().map_err(io::Error::other)?;
                    }
                    operation_count += 1;
                    Ok(())
                },
                || Ok((QPC, 1_000)),
                crate::windows::native::uptime_ms,
            );
        },
    )?;

    worker.check(move |worker| {
        register_pointer_owner(worker, QPC);
        super::submit_gesture(worker, 3, BindingKind::Tap, TAP_TOKEN, QPC);
        for direction in [Direction::Down, Direction::Up] {
            let operation = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
            assert_eq!(
                (operation.target, operation.direction),
                (left_mouse(), direction)
            );
        }

        assert!(worker.try_submit_frame(Message::Drag {
            generation: 1,
            sequence: 4,
            connection_id: 1,
            captured_qpc: QPC,
            tap_token: TAP_TOKEN,
            phase: DragPhase::Begin,
        }));
        let blocked_down = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(
            (blocked_down.target, blocked_down.direction),
            (left_mouse(), Direction::Down)
        );
        entered.recv_timeout(WORKER_TEST_TIMEOUT)?;

        // Queue an ordinary LMB press before invalidating only the contact gesture's epoch.
        // The current generation and physical activity remain eligible.
        submit_held(worker, 5, 1, QPC);
        assert!(worker.try_submit_frame(Message::Drag {
            generation: 1,
            sequence: 6,
            connection_id: 1,
            captured_qpc: 0,
            tap_token: TAP_TOKEN,
            phase: DragPhase::Cancel,
        }));
        resume.try_send(())?;

        for direction in [Direction::Up, Direction::Down] {
            let operation = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
            assert_eq!(
                (operation.target, operation.direction),
                (left_mouse(), direction)
            );
        }
        submit_held(worker, 7, 0, QPC);
        let physical_release = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(
            (physical_release.target, physical_release.direction),
            (left_mouse(), Direction::Up)
        );
        assert!(operations.try_recv().is_err());
        Ok(())
    })?;
    Ok(())
}

#[derive(Clone, Copy, Debug)]
enum DragProbeChange {
    ExpireFrame,
    LoseContact,
    FailClock,
}

fn drag_probe_change(change: DragProbeChange) -> Result<(), Box<dyn std::error::Error>> {
    const QPC: u64 = 10_000;
    const TAP_TOKEN: u64 = 77;
    let power = Arc::new(PowerState::default());
    let wakes = Arc::new(WakeEvents::new()?);
    let clock = Arc::new(AtomicU64::new(QPC));
    let worker_clock = Arc::clone(&clock);
    let (called, operations) = sync_channel(8);
    let (blocked, entered) = sync_channel(1);
    let (resume, resumed) = sync_channel(1);
    let worker = start_input_worker_with_configuration(
        tap_lmb_configuration(&[&[Action::Held(test_key())]], true),
        &power,
        &wakes,
        move |launch| {
            let mut new_mouse_downs = 0;
            worker::run_with_native_ports(
                launch,
                move |_, _, check| {
                    if check == TargetCheck::Mouse(MouseCheckKind::NewDown) {
                        new_mouse_downs += 1;
                        if new_mouse_downs == 2 {
                            assert!(blocked.try_send(()).is_ok());
                            assert!(resumed.recv_timeout(WORKER_TEST_TIMEOUT).is_ok());
                        }
                    }
                    MouseCheck::Allowed
                },
                |_, _| panic!("no pointer movement"),
                |_, _| panic!("no mouse wheel"),
                move |operation| called.send(operation).map_err(io::Error::other),
                || match worker_clock.load(Ordering::Acquire) {
                    0 => Err(io::Error::other("clock unavailable")),
                    now => Ok((now, 1_000)),
                },
                crate::windows::native::uptime_ms,
            );
        },
    )?;

    worker.check(move |worker| {
        register_pointer_owner(worker, QPC);
        submit_held(worker, 3, 1, QPC);
        super::submit_gesture(worker, 4, BindingKind::Tap, TAP_TOKEN, QPC);
        let next = || {
            let operation = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
            Ok::<_, std::sync::mpsc::RecvTimeoutError>((operation.target, operation.direction))
        };
        assert_eq!(next()?, (test_key(), Direction::Down));
        assert_eq!(next()?, (left_mouse(), Direction::Down));
        assert_eq!(next()?, (left_mouse(), Direction::Up));
        assert!(worker.try_submit_frame(Message::Drag {
            generation: 1,
            sequence: 5,
            connection_id: 1,
            captured_qpc: QPC,
            tap_token: TAP_TOKEN,
            phase: DragPhase::Begin,
        }));
        entered.recv_timeout(WORKER_TEST_TIMEOUT)?;

        match change {
            DragProbeChange::ExpireFrame => clock.store(QPC + 251, Ordering::Release),
            DragProbeChange::LoseContact => {
                assert!(worker.try_submit_frame(Message::PointerLost {
                    generation: 1,
                    sequence: 6,
                    connection_id: 1,
                }));
            }
            DragProbeChange::FailClock => clock.store(0, Ordering::Release),
        }
        resume.try_send(())?;

        if matches!(change, DragProbeChange::FailClock) {
            assert_eq!(recv_message(worker), Message::Revoke { generation: 1 });
            assert_eq!(next()?, (test_key(), Direction::Up));
            assert!(worker.failed());
        } else {
            let qpc = clock.load(Ordering::Acquire);
            submit_held(worker, 7, 0, qpc);
            submit_held(worker, 8, 1, qpc);
            assert_eq!(next()?, (test_key(), Direction::Up));
            assert_eq!(next()?, (test_key(), Direction::Down));
            submit_held(worker, 9, 0, qpc);
            assert_eq!(next()?, (test_key(), Direction::Up));
            assert!(worker.try_recv_output().is_none());
            assert!(!worker.failed());
        }
        assert!(operations.try_recv().is_err());
        Ok(())
    })?;
    Ok(())
}

#[test]
fn expired_drag_during_target_probe_keeps_keyboard_generation()
-> Result<(), Box<dyn std::error::Error>> {
    drag_probe_change(DragProbeChange::ExpireFrame)
}

#[test]
fn lost_contact_during_drag_target_probe_keeps_keyboard_generation()
-> Result<(), Box<dyn std::error::Error>> {
    drag_probe_change(DragProbeChange::LoseContact)
}

#[test]
fn qpc_failure_during_drag_target_probe_revokes_and_releases_keyboard()
-> Result<(), Box<dyn std::error::Error>> {
    drag_probe_change(DragProbeChange::FailClock)
}

#[test]
fn qpc_failure_after_tap_up_revokes_without_releasing_the_click_twice()
-> Result<(), Box<dyn std::error::Error>> {
    const QPC: u64 = 10_000;
    let power = Arc::new(PowerState::default());
    let wakes = Arc::new(WakeEvents::new()?);
    let (called, operations) = sync_channel(6);
    let worker = start_input_worker_with_configuration(
        tap_lmb_configuration(&[&[Action::Held(test_key())]], true),
        &power,
        &wakes,
        move |launch| {
            let tap_released = Cell::new(false);
            worker::run_with_native_ports(
                launch,
                |_, _, _| MouseCheck::Allowed,
                |_, _| panic!("no pointer movement"),
                |_, _| panic!("no mouse wheel"),
                |operation| {
                    if (operation.target, operation.direction) == (left_mouse(), Direction::Up) {
                        tap_released.set(true);
                    }
                    called.send(operation).map_err(io::Error::other)
                },
                || {
                    if tap_released.get() {
                        Err(io::Error::other("clock unavailable"))
                    } else {
                        Ok((QPC, 1_000))
                    }
                },
                crate::windows::native::uptime_ms,
            );
        },
    )?;
    worker.check(move |worker| {
        register_pointer_owner(worker, QPC);
        submit_held(worker, 3, 1, QPC);
        super::submit_gesture(worker, 4, BindingKind::Tap, 77, QPC);
        assert_eq!(recv_message(worker), Message::Revoke { generation: 1 });
        for expected in [
            (test_key(), Direction::Down),
            (left_mouse(), Direction::Down),
            (left_mouse(), Direction::Up),
            (test_key(), Direction::Up),
        ] {
            let operation = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
            assert_eq!((operation.target, operation.direction), expected);
        }
        assert!(operations.try_recv().is_err());
        assert!(worker.failed());
        Ok(())
    })?;
    Ok(())
}

#[test]
fn tap_to_drag_admission_expires_at_five_hundred_milliseconds_and_consumes_the_token()
-> Result<(), Box<dyn std::error::Error>> {
    const FREQUENCY: u64 = 1_000;
    let power = Arc::new(PowerState::default());
    let wakes = Arc::new(WakeEvents::new()?);
    let clock = Arc::new(AtomicU64::new(1_000));
    let worker_clock = Arc::clone(&clock);
    let (called, operations) = sync_channel(4);
    let worker = start_input_worker_with_configuration(
        tap_lmb_configuration(&[&[Action::Held(test_key())]], true),
        &power,
        &wakes,
        move |launch| {
            worker::run_with_native_ports(
                launch,
                |_, _, _| MouseCheck::Allowed,
                |_, _| Ok(()),
                |_, _| Ok(()),
                move |operation| match called.try_send(operation) {
                    Ok(()) | Err(TrySendError::Disconnected(_)) => Ok(()),
                    Err(error) => Err(io::Error::other(error)),
                },
                || Ok((worker_clock.load(Ordering::Acquire), FREQUENCY)),
                crate::windows::native::uptime_ms,
            );
        },
    )?;
    worker.check(move |worker| {
        register_pointer_owner(worker, 1_000);
        super::submit_gesture(worker, 3, BindingKind::Tap, 7, 1_000);
        for direction in [Direction::Down, Direction::Up] {
            assert_eq!(
                operations.recv_timeout(WORKER_TEST_TIMEOUT)?.direction,
                direction
            );
        }

        clock.store(1_501, Ordering::Release);
        let begin = Message::Drag {
            generation: 1,
            sequence: 4,
            connection_id: 1,
            captured_qpc: 1_501,
            tap_token: 7,
            phase: DragPhase::Begin,
        };
        assert!(worker.try_submit_frame(begin));
        // The new time would pass both age checks with an intact permit.
        assert!(worker.try_submit_frame(Message::Drag {
            generation: 1,
            sequence: 5,
            connection_id: 1,
            captured_qpc: 1_500,
            tap_token: 7,
            phase: DragPhase::Begin,
        }));
        submit_held(worker, 6, 1, 1_501);
        let operation = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(operation.target, test_key());
        assert_eq!(operation.direction, Direction::Down);
        Ok(())
    })?;
    Ok(())
}

#[test]
fn settled_tap_permit_survives_contact_freshness_window() -> Result<(), Box<dyn std::error::Error>>
{
    const QPC: u64 = 10_000;
    const TAP_TOKEN: u64 = 91;
    let power = Arc::new(PowerState::default());
    let wakes = Arc::new(WakeEvents::new()?);
    let clock_stage = Arc::new(AtomicUsize::new(0));
    let worker_clock_stage = Arc::clone(&clock_stage);
    let (called, operations) = sync_channel(4);
    let worker = start_input_worker_with_configuration(
        tap_lmb_configuration(&[], true),
        &power,
        &wakes,
        move |launch| {
            let worker_stage = Arc::clone(&worker_clock_stage);
            worker::run_with_native_ports(
                launch,
                |_, _, _| MouseCheck::Allowed,
                |_, _| Ok(()),
                |_, _| Ok(()),
                move |operation| {
                    if operation.target.is_left_mouse() && operation.direction == Direction::Up {
                        worker_stage.store(1, Ordering::Release);
                    }
                    called.send(operation).map_err(io::Error::other)
                },
                move || {
                    let qpc = match worker_clock_stage.try_update(
                        Ordering::AcqRel,
                        Ordering::Acquire,
                        |stage| (stage == 1).then_some(2),
                    ) {
                        Ok(1) => QPC + 249,
                        Err(2) => QPC + 251,
                        _ => QPC,
                    };
                    Ok((qpc, 1_000))
                },
                crate::windows::native::uptime_ms,
            );
        },
    )?;

    worker.check(move |worker| {
        register_pointer_owner(worker, QPC);
        super::submit_gesture(worker, 3, BindingKind::Tap, TAP_TOKEN, QPC);
        for direction in [Direction::Down, Direction::Up] {
            let operation = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
            assert_eq!(
                (operation.target, operation.direction),
                (left_mouse(), direction)
            );
        }

        assert!(worker.try_submit_frame(Message::Drag {
            generation: 1,
            sequence: 4,
            connection_id: 1,
            captured_qpc: QPC + 251,
            tap_token: TAP_TOKEN,
            phase: DragPhase::Begin,
        }));
        let down = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(
            (down.target, down.direction),
            (left_mouse(), Direction::Down)
        );
        assert!(worker.try_submit_frame(Message::Drag {
            generation: 1,
            sequence: 5,
            connection_id: 1,
            captured_qpc: 0,
            tap_token: TAP_TOKEN,
            phase: DragPhase::End,
        }));
        let up = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!((up.target, up.direction), (left_mouse(), Direction::Up));
        assert!(operations.try_recv().is_err());
        assert!(worker.try_recv_output().is_none());
        Ok(())
    })?;
    Ok(())
}

#[derive(Debug, Eq, PartialEq)]
enum DragDelivery {
    Button(Direction),
    Move(i32, i32),
}

#[test]
fn admitted_drag_delivers_motion_between_its_down_and_end_release()
-> Result<(), Box<dyn std::error::Error>> {
    const QPC: u64 = 1_000;
    let power = Arc::new(PowerState::default());
    let wakes = Arc::new(WakeEvents::new()?);
    let (called, delivered) = sync_channel(6);
    let moved = called.clone();
    let worker = start_input_worker_with_configuration(
        tap_lmb_configuration(&[], true),
        &power,
        &wakes,
        move |launch| {
            worker::run_with_native_ports(
                launch,
                |_, _, _| MouseCheck::Allowed,
                move |dx, dy| {
                    moved
                        .try_send(DragDelivery::Move(dx, dy))
                        .map_err(io::Error::other)
                },
                |_, _| panic!("a drag does not deliver wheel input"),
                move |operation| {
                    assert_eq!(operation.target, left_mouse());
                    called
                        .try_send(DragDelivery::Button(operation.direction))
                        .map_err(io::Error::other)
                },
                || Ok((QPC, 1_000)),
                crate::windows::native::uptime_ms,
            );
        },
    )?;
    worker.check(move |worker| {
        register_pointer_owner(worker, QPC);
        super::submit_gesture(worker, 3, BindingKind::Tap, 8, QPC);
        assert!(worker.try_submit_frame(Message::Drag {
            generation: 1,
            sequence: 4,
            connection_id: 1,
            captured_qpc: QPC,
            tap_token: 8,
            phase: DragPhase::Begin,
        }));
        assert!(worker.try_submit_frame(Message::Move {
            generation: 1,
            sequence: 5,
            connection_id: 1,
            captured_qpc: QPC,
            dx: 17,
            dy: -2,
            tap_token: 8,
        }));
        assert!(worker.try_submit_frame(Message::Drag {
            generation: 1,
            sequence: 6,
            connection_id: 1,
            captured_qpc: 0,
            tap_token: 8,
            phase: DragPhase::End,
        }));
        for expected in [
            DragDelivery::Button(Direction::Down),
            DragDelivery::Button(Direction::Up),
            DragDelivery::Button(Direction::Down),
            DragDelivery::Move(17, -2),
            DragDelivery::Button(Direction::Up),
        ] {
            assert_eq!(delivered.recv_timeout(WORKER_TEST_TIMEOUT)?, expected);
        }
        assert!(worker.try_recv_output().is_none());
        Ok(())
    })?;
    Ok(())
}

#[test]
fn a_tap_sharing_a_persistent_left_mouse_owner_cannot_authorize_drag()
-> Result<(), Box<dyn std::error::Error>> {
    const QPC: u64 = 1_000;
    let power = Arc::new(PowerState::default());
    let wakes = Arc::new(WakeEvents::new()?);
    let (called, operations) = sync_channel(4);
    let worker = start_input_worker_with_configuration(
        tap_lmb_configuration(&[&[Action::Held(left_mouse())]], true),
        &power,
        &wakes,
        move |launch| {
            worker::run_with_native_ports(
                launch,
                |_, _, _| MouseCheck::Allowed,
                |_, _| Ok(()),
                |_, _| Ok(()),
                move |operation| match called.try_send(operation) {
                    Ok(()) | Err(TrySendError::Disconnected(_)) => Ok(()),
                    Err(error) => Err(io::Error::other(error)),
                },
                || Ok((QPC, 1_000)),
                crate::windows::native::uptime_ms,
            );
        },
    )?;
    worker.check(move |worker| {
        register_pointer_owner(worker, QPC);
        submit_held(worker, 3, 1, QPC);
        let down = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(
            (down.target, down.direction),
            (left_mouse(), Direction::Down)
        );

        super::submit_gesture(worker, 4, BindingKind::Tap, 27, QPC);
        assert!(worker.try_submit_frame(Message::Drag {
            generation: 1,
            sequence: 5,
            connection_id: 1,
            captured_qpc: QPC,
            tap_token: 27,
            phase: DragPhase::Begin,
        }));
        submit_held(worker, 6, 0, QPC);

        let up = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!((up.target, up.direction), (left_mouse(), Direction::Up));
        assert!(operations.try_recv().is_err());
        Ok(())
    })?;
    Ok(())
}

#[test]
fn a_local_held_mouse_denial_cancels_only_drag_and_still_releases_its_confirmed_down()
-> Result<(), Box<dyn std::error::Error>> {
    const QPC: u64 = 1_000;
    let power = Arc::new(PowerState::default());
    let wakes = Arc::new(WakeEvents::new()?);
    let (called, operations) = sync_channel(8);
    let worker = start_input_worker_with_configuration(
        tap_lmb_configuration(&[&[Action::Held(test_key())]], true),
        &power,
        &wakes,
        move |launch| {
            worker::run_with_native_ports(
                launch,
                |_, _, kind| match kind {
                    TargetCheck::Foreground | TargetCheck::Mouse(MouseCheckKind::NewDown) => {
                        MouseCheck::Allowed
                    }
                    TargetCheck::Mouse(MouseCheckKind::Held) => MouseCheck::DeniedLocally,
                },
                |_, _| panic!("a denied hold must not deliver movement"),
                |_, _| Ok(()),
                move |operation| match called.try_send(operation) {
                    Ok(()) | Err(TrySendError::Disconnected(_)) => Ok(()),
                    Err(error) => Err(io::Error::other(error)),
                },
                || Ok((QPC, 1_000)),
                crate::windows::native::uptime_ms,
            );
        },
    )?;
    worker.check(move |worker| {
        register_pointer_owner(worker, QPC);
        super::submit_gesture(worker, 3, BindingKind::Tap, 12, QPC);
        for direction in [Direction::Down, Direction::Up] {
            assert_eq!(
                operations.recv_timeout(WORKER_TEST_TIMEOUT)?.direction,
                direction
            );
        }
        assert!(worker.try_submit_frame(Message::Drag {
            generation: 1,
            sequence: 4,
            connection_id: 1,
            captured_qpc: QPC,
            tap_token: 12,
            phase: DragPhase::Begin,
        }));
        assert_eq!(
            operations.recv_timeout(WORKER_TEST_TIMEOUT)?.direction,
            Direction::Down
        );
        // Either a movement or the held deadline may observe local denial first.
        assert!(worker.try_submit_frame(Message::Move {
            generation: 1,
            sequence: 5,
            connection_id: 1,
            captured_qpc: QPC,
            dx: 1,
            dy: 0,
            tap_token: 12,
        }));
        let up = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!((up.target, up.direction), (left_mouse(), Direction::Up));
        // An invalid frame or a full revoke would discard this same-generation activity.
        submit_held(worker, 6, 1, QPC);
        let key = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!((key.target, key.direction), (test_key(), Direction::Down));
        assert!(operations.try_recv().is_err());
        assert!(worker.try_recv_output().is_none());
        Ok(())
    })?;
    Ok(())
}
