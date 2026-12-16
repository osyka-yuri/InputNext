use std::cell::Cell;
use std::io;
use std::sync::Arc;
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::mpsc::sync_channel;

use super::super::{
    WORKER_TEST_TIMEOUT, recv_message, start_input_worker_with_configuration, submit_gesture,
    submit_held,
};
use super::{left_mouse, register_pointer_owner, tap_lmb_configuration, test_key};
use crate::windows::delivery::worker;
use crate::windows::mouse_admission::MouseCheck;
use crate::windows::native::WakeEvents;
use crate::windows::power::PowerState;
use inputnext_delivery::{Action, BindingKind, Direction, Message};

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
        submit_gesture(worker, 4, BindingKind::Tap, 77, QPC);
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

fn delayed_tap_at_age(age_ms: u64, deliver_tap: bool) -> Result<(), Box<dyn std::error::Error>> {
    const QPC: u64 = 10_000;
    let power = Arc::new(PowerState::default());
    let wakes = Arc::new(WakeEvents::new()?);
    let clock = Arc::new(AtomicU64::new(QPC));
    let worker_clock = Arc::clone(&clock);
    let (called, operations) = sync_channel(6);
    let configuration = tap_lmb_configuration(&[&[Action::Held(test_key())]], false);
    let worker =
        start_input_worker_with_configuration(configuration, &power, &wakes, move |launch| {
            worker::run_with_native_ports(
                launch,
                |_, _, _| MouseCheck::Allowed,
                |_, _| panic!("tap observations do not move the pointer"),
                |_, _| panic!("tap observations do not send wheel input"),
                move |operation| called.send(operation).map_err(io::Error::other),
                move || Ok((worker_clock.load(Ordering::Acquire), 1_000)),
                crate::windows::native::uptime_ms,
            );
        })?;

    worker.check(move |worker| {
        register_pointer_owner(worker, QPC);

        // The physical press is observed after the tap's original capture time.
        clock.store(QPC + 100, Ordering::Release);
        submit_held(worker, 3, 1, QPC + 100);
        let physical_down = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(
            (physical_down.target, physical_down.direction),
            (test_key(), Direction::Down)
        );

        // C++ publishes a delayed single tap with its original observation QPC.
        clock.store(QPC + age_ms, Ordering::Release);
        submit_gesture(worker, 4, BindingKind::Tap, 12, QPC);
        if deliver_tap {
            for direction in [Direction::Down, Direction::Up] {
                let operation = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
                assert_eq!(
                    (operation.target, operation.direction),
                    (left_mouse(), direction)
                );
            }
        } else {
            assert!(operations.try_recv().is_err());
        }

        // Expiring the optional gesture must preserve the physical level state.
        submit_held(worker, 5, 0, QPC + age_ms);
        let physical_up = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(
            (physical_up.target, physical_up.direction),
            (test_key(), Direction::Up)
        );
        assert!(operations.try_recv().is_err());
        assert!(worker.try_recv_output().is_none());
        assert!(!worker.failed());
        Ok(())
    })?;
    Ok(())
}

#[test]
fn delayed_single_tap_uses_original_qpc_at_250_ms_cutoff() -> Result<(), Box<dyn std::error::Error>>
{
    delayed_tap_at_age(212, true)?;
    delayed_tap_at_age(249, true)?;
    delayed_tap_at_age(250, false)?;
    delayed_tap_at_age(251, false)
}
