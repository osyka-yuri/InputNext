use std::io;
use std::sync::Arc;
use std::sync::atomic::{AtomicU64, AtomicUsize, Ordering};
use std::sync::mpsc::{TrySendError, sync_channel};

use super::super::{
    WORKER_TEST_TIMEOUT, configuration, recv_message, start_input_worker_with_configuration,
    submit_gesture, submit_held, submit_wheel_edges,
};
use super::{left_mouse, register_pointer_owner, test_key};
use crate::windows::delivery::worker::{self, TargetCheck};
use crate::windows::mouse_admission::{MouseCheck, MouseCheckKind};
use crate::windows::native::{WakeEvents, current_qpc};
use crate::windows::power::PowerState;
use inputnext_delivery::{Action, BindingKind, Direction, Message, WheelAxis, WheelDirection};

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

        submit_gesture(worker, 4, BindingKind::SwipeRight, 0, QPC);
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
