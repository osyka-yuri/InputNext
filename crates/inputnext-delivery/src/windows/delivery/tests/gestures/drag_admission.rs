use std::io;
use std::sync::Arc;
use std::sync::atomic::{AtomicU64, AtomicUsize, Ordering};
use std::sync::mpsc::{TrySendError, sync_channel};

use super::super::{
    WORKER_TEST_TIMEOUT, recv_message, start_input_worker_with_configuration, submit_gesture,
    submit_held,
};
use super::{left_mouse, register_pointer_owner, tap_lmb_configuration, test_key};
use crate::windows::delivery::worker::{self, TargetCheck};
use crate::windows::mouse_admission::{MouseCheck, MouseCheckKind};
use crate::windows::native::WakeEvents;
use crate::windows::power::PowerState;
use inputnext_delivery::{Action, BindingKind, Direction, DragPhase, Message};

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
        submit_gesture(worker, 4, BindingKind::Tap, TAP_TOKEN, QPC);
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
fn frame_expiry_during_target_probe_preserves_keyboard_generation()
-> Result<(), Box<dyn std::error::Error>> {
    drag_probe_change(DragProbeChange::ExpireFrame)
}

#[test]
fn contact_loss_during_target_probe_preserves_keyboard_generation()
-> Result<(), Box<dyn std::error::Error>> {
    drag_probe_change(DragProbeChange::LoseContact)
}

#[test]
fn qpc_failure_during_target_probe_revokes_and_releases_keyboard()
-> Result<(), Box<dyn std::error::Error>> {
    drag_probe_change(DragProbeChange::FailClock)
}

#[test]
fn retouch_after_500_ms_consumes_the_expired_token() -> Result<(), Box<dyn std::error::Error>> {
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
        submit_gesture(worker, 3, BindingKind::Tap, 7, 1_000);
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
        submit_gesture(worker, 3, BindingKind::Tap, TAP_TOKEN, QPC);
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
