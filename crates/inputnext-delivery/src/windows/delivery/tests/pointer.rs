use std::cell::Cell;
use std::io;
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::mpsc::{TrySendError, sync_channel};

use super::super::DeliveryWorker;
use super::super::worker::{self, TargetCheck};
use super::{WORKER_TEST_TIMEOUT, mouse_and_key_worker, recv_message, submit_held};
use crate::windows::mouse_admission::{MouseCheck, MouseCheckKind};
use crate::windows::native::WakeEvents;
use crate::windows::power::PowerState;
use inputnext_delivery::{Direction, Message, Target};

const MOTION_QPC: u64 = 10_000;

fn register_pointer(worker: &DeliveryWorker) {
    assert!(worker.try_submit_frame(Message::Baseline {
        generation: 1,
        sequence: 1,
        connection_id: 1,
        captured_qpc: MOTION_QPC,
    }));
    ready_pointer(worker, 2);
}

fn ready_pointer(worker: &DeliveryWorker, sequence: u64) {
    assert!(worker.try_submit_frame(Message::PointerReady {
        generation: 1,
        sequence,
        connection_id: 1,
        captured_qpc: MOTION_QPC,
    }));
}

fn submit_move(
    worker: &DeliveryWorker,
    sequence: u64,
    connection_id: u64,
    captured_qpc: u64,
    dx: i32,
    dy: i32,
) {
    assert!(worker.try_submit_frame(Message::Move {
        generation: 1,
        sequence,
        connection_id,
        captured_qpc,
        dx,
        dy,
        tap_token: 0,
    }));
}

#[test]
fn pointer_motion_requires_ready_freshness_and_drops_a_lost_hold_interval_until_neutral()
-> Result<(), Box<dyn std::error::Error>> {
    let power = Arc::new(PowerState::default());
    let wakes = Arc::new(WakeEvents::new()?);
    let held_allowed = Arc::new(AtomicBool::new(true));
    let button_hold_check = Arc::clone(&held_allowed);
    let (called, operations) = sync_channel(4);
    let (move_sender, move_receiver) = sync_channel(4);
    let worker = mouse_and_key_worker(&power, &wakes, move |launch| {
        worker::run_with_native(
            launch,
            move |_, _, kind| match kind {
                TargetCheck::Mouse(MouseCheckKind::Held)
                    if !button_hold_check.load(Ordering::Acquire) =>
                {
                    MouseCheck::DeniedLocally
                }
                _ => MouseCheck::Allowed,
            },
            move |dx, dy| match move_sender.try_send((dx, dy)) {
                Ok(()) | Err(TrySendError::Disconnected(_)) => Ok(()),
                Err(error) => Err(io::Error::other(error)),
            },
            |operation| match called.try_send(operation) {
                Ok(()) | Err(TrySendError::Disconnected(_)) => Ok(()),
                Err(error) => Err(io::Error::other(error)),
            },
            || Ok((MOTION_QPC, 1_000)),
        );
    })?;

    worker.check(move |worker| {
        register_pointer(worker);
        submit_move(worker, 3, 1, MOTION_QPC, 3, -2);
        assert_eq!(move_receiver.recv_timeout(WORKER_TEST_TIMEOUT)?, (3, -2));

        submit_held(worker, 4, 0b01, MOTION_QPC);
        let down = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(down.direction, Direction::Down);
        assert!(down.target.is_mouse());

        // Queue motions from the failed in-client hold followed by its physical neutral sample.
        held_allowed.store(false, Ordering::Release);
        submit_move(worker, 5, 1, MOTION_QPC, 10, 0);
        submit_move(worker, 6, 1, MOTION_QPC, 11, 0);
        submit_held(worker, 7, 0b10, MOTION_QPC);

        let up = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(up.direction, Direction::Up);
        assert_eq!(up.target, down.target);
        // The key press confirms that the local mouse denial preserved the delivery grant.
        let keyboard_down = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(keyboard_down.direction, Direction::Down);
        assert!(matches!(keyboard_down.target, Target::Key(_)));

        // Neutral held state precedes this move, so PointerReady is unnecessary.
        submit_move(worker, 8, 1, MOTION_QPC, 12, 0);
        assert_eq!(move_receiver.recv_timeout(WORKER_TEST_TIMEOUT)?, (12, 0));
        assert!(move_receiver.try_recv().is_err()); // Old hold interval motions 10 and 11 were dropped.

        // A stale step is dropped, and the next fresh sequence still gets through.
        submit_move(worker, 9, 1, MOTION_QPC - 30, 99, 0);
        submit_move(worker, 10, 1, MOTION_QPC, 13, 0);
        assert_eq!(move_receiver.recv_timeout(WORKER_TEST_TIMEOUT)?, (13, 0));
        assert!(move_receiver.try_recv().is_err());
        Ok(())
    })
}

#[test]
fn pointer_loss_during_probe_cancels_only_the_old_motion() -> Result<(), Box<dyn std::error::Error>>
{
    let power = Arc::new(PowerState::default());
    let wakes = Arc::new(WakeEvents::new()?);
    let (probing, probe_entered) = sync_channel(1);
    let (resume, probe_resume) = sync_channel(1);
    let (injected, moves) = sync_channel(2);
    let worker = mouse_and_key_worker(&power, &wakes, move |launch| {
        let mut waiting = true;
        worker::run_with_native(
            launch,
            |_, _, kind| {
                assert_eq!(kind, TargetCheck::Foreground);
                if std::mem::take(&mut waiting) {
                    let _ = probing.try_send(());
                    let _ = probe_resume.recv();
                }
                MouseCheck::Allowed
            },
            |dx, dy| {
                let _ = injected.try_send((dx, dy));
                Ok(())
            },
            |_| Ok(()),
            || Ok((MOTION_QPC, 1_000)),
        );
    })?;
    worker.check(move |worker| {
        register_pointer(worker);
        submit_move(worker, 3, 1, MOTION_QPC, 1, 0);
        probe_entered.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert!(worker.try_submit_frame(Message::PointerLost {
            generation: 1,
            sequence: 4,
            connection_id: 1,
        }));
        ready_pointer(worker, 5);
        submit_move(worker, 6, 1, MOTION_QPC, 2, 0);
        resume.try_send(())?;

        assert_eq!(moves.recv_timeout(WORKER_TEST_TIMEOUT)?, (2, 0));
        assert!(worker.try_recv_output().is_none());
        Ok(())
    })
}

#[test]
fn reset_observed_after_pointer_probe_prevents_insertion() -> Result<(), Box<dyn std::error::Error>>
{
    let power = Arc::new(PowerState::default());
    let wakes = Arc::new(WakeEvents::new()?);
    let (injected, moves) = sync_channel(1);
    let worker = mouse_and_key_worker(&power, &wakes, move |launch| {
        let control = Arc::clone(&launch.control);
        let probe_completed = Cell::new(false);
        worker::run_with_native(
            launch,
            |_, _, _| {
                probe_completed.set(true);
                MouseCheck::Allowed
            },
            |dx, dy| {
                let _ = injected.try_send((dx, dy));
                Ok(())
            },
            |_| Ok(()),
            || {
                if probe_completed.replace(false) {
                    // Publish a reset in the last QPC read, after native admission returned.
                    control.reset_generation.store(1, Ordering::Release);
                }
                Ok((MOTION_QPC, 1_000))
            },
        );
    })?;
    worker.check(move |worker| {
        register_pointer(worker);
        submit_move(worker, 3, 1, MOTION_QPC, 1, 0);
        assert_eq!(recv_message(worker), Message::Revoke { generation: 1 });
        assert_eq!(recv_message(worker), Message::Grant { generation: 2 });
        assert!(moves.try_recv().is_err());
        Ok(())
    })
}

#[test]
fn delayed_reset_for_previous_generation_does_not_block_current_pointer_move()
-> Result<(), Box<dyn std::error::Error>> {
    let power = Arc::new(PowerState::default());
    let wakes = Arc::new(WakeEvents::new()?);
    let (injected, moves) = sync_channel(1);
    let worker = mouse_and_key_worker(&power, &wakes, move |launch| {
        let control = Arc::clone(&launch.control);
        let probe_completed = Cell::new(false);
        worker::run_with_native(
            launch,
            |_, _, _| {
                probe_completed.set(true);
                MouseCheck::Allowed
            },
            move |dx, dy| {
                let _ = injected.try_send((dx, dy));
                Ok(())
            },
            |_| Ok(()),
            || {
                if probe_completed.replace(false) {
                    // This reset was captured for generation 1 and arrives while generation 2
                    // is being probed. Generation admission must ignore this older request.
                    control.reset_generation.store(1, Ordering::Release);
                }
                Ok((MOTION_QPC, 1_000))
            },
        );
    })?;
    worker.check(move |worker| {
        worker.request_reset_generation(1);
        assert_eq!(recv_message(worker), Message::Revoke { generation: 1 });
        assert_eq!(recv_message(worker), Message::Grant { generation: 2 });
        assert!(worker.try_submit_frame(Message::Baseline {
            generation: 2,
            sequence: 1,
            connection_id: 1,
            captured_qpc: MOTION_QPC,
        }));
        assert!(worker.try_submit_frame(Message::PointerReady {
            generation: 2,
            sequence: 2,
            connection_id: 1,
            captured_qpc: MOTION_QPC,
        }));
        assert!(worker.try_submit_frame(Message::Move {
            generation: 2,
            sequence: 3,
            connection_id: 1,
            captured_qpc: MOTION_QPC,
            dx: 4,
            dy: -3,
            tap_token: 0,
        }));
        assert_eq!(moves.recv_timeout(WORKER_TEST_TIMEOUT)?, (4, -3));
        assert!(worker.try_recv_output().is_none());
        Ok(())
    })
}
