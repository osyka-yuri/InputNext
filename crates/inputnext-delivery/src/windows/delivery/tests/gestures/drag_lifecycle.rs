use std::io;
use std::sync::Arc;
use std::sync::mpsc::{TrySendError, sync_channel};

use super::super::{
    WORKER_TEST_TIMEOUT, start_input_worker_with_configuration, submit_gesture, submit_held,
};
use super::{left_mouse, register_pointer_owner, tap_lmb_configuration, test_key};
use crate::windows::delivery::worker::{self, TargetCheck};
use crate::windows::mouse_admission::{MouseCheck, MouseCheckKind};
use crate::windows::native::{WakeEvents, current_qpc};
use crate::windows::power::PowerState;
use inputnext_delivery::{Action, BindingKind, Direction, DragPhase, Message};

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
        submit_gesture(worker, 3, BindingKind::Tap, 0x1234, tap_qpc);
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

#[derive(Debug, Eq, PartialEq)]
enum DragDelivery {
    Button(Direction),
    Move(i32, i32),
}

#[test]
fn motion_is_delivered_between_press_and_release() -> Result<(), Box<dyn std::error::Error>> {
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
        submit_gesture(worker, 3, BindingKind::Tap, 8, QPC);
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

        submit_gesture(worker, 4, BindingKind::Tap, 27, QPC);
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
        submit_gesture(worker, 3, BindingKind::Tap, 12, QPC);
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
