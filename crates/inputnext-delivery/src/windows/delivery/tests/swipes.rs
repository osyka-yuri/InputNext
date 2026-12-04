use std::io;
use std::sync::Arc;
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::mpsc::{TrySendError, sync_channel};

use super::super::worker::{self, TargetCheck};
use super::{
    TestWorker, WORKER_TEST_TIMEOUT, configuration, recv_message,
    start_input_worker_with_configuration, submit_held,
};
use crate::windows::mouse_admission::MouseCheck;
use crate::windows::native::{WakeEvents, current_qpc};
use crate::windows::power::{PowerLease, PowerState};
use inputnext_delivery::{
    Action, BindingKind, Direction, KeyCode, Message, MouseButton, SessionConfiguration, Target,
};

fn key(id: u16) -> Target {
    match KeyCode::new(id) {
        Ok(key) => Target::Key(key),
        Err(error) => panic!("invalid fixture key: {}", error.id),
    }
}

fn mouse_button(id: u16) -> Target {
    match MouseButton::from_id(id) {
        Some(button) => Target::Mouse(button),
        None => panic!("invalid fixture mouse button: {id}"),
    }
}

fn start_swipe_worker(
    target: Target,
    kind: BindingKind,
    power: &Arc<PowerState>,
    wakes: &Arc<WakeEvents>,
    run: impl FnOnce(super::super::WorkerLaunch) + Send + 'static,
) -> io::Result<TestWorker> {
    let action = [Action::Held(target)];
    start_input_worker_with_configuration(
        configuration(&[], &[(kind, &action)], false, false, false),
        power,
        wakes,
        run,
    )
}

fn register_swipe_owner(worker: &super::super::DeliveryWorker) -> io::Result<u64> {
    let (qpc, _) = current_qpc()?;
    register_swipe_owner_at(worker, qpc);
    Ok(qpc)
}

fn register_swipe_owner_at(worker: &super::super::DeliveryWorker, qpc: u64) {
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

fn submit_swipe(worker: &super::super::DeliveryWorker, kind: BindingKind, sequence: u64, qpc: u64) {
    super::submit_gesture(worker, sequence, kind, 0, qpc);
}

fn cancellation_configuration() -> SessionConfiguration {
    let left = [Action::Held(key(0x30))];
    let right = [Action::Held(key(0x1e))];
    configuration(
        &[],
        &[
            (BindingKind::SwipeLeft, &left),
            (BindingKind::SwipeRight, &right),
        ],
        false,
        false,
        false,
    )
}

#[test]
fn swipe_gesture_pulses_keyboard_and_mouse_actions_once_each()
-> Result<(), Box<dyn std::error::Error>> {
    for (kind, target) in [
        (BindingKind::SwipeLeft, key(0x1e)),
        (BindingKind::SwipeRight, mouse_button(1)),
    ] {
        let power = Arc::new(PowerState::default());
        let wakes = Arc::new(WakeEvents::new()?);
        let (called, operations) = sync_channel(2);
        let worker = start_swipe_worker(target, kind, &power, &wakes, move |launch| {
            worker::run_with_native(
                launch,
                |_, _, _| MouseCheck::Allowed,
                |_, _| Ok(()),
                move |operation| match called.try_send(operation) {
                    Ok(()) | Err(TrySendError::Disconnected(_)) => Ok(()),
                    Err(error) => Err(io::Error::other(error)),
                },
                current_qpc,
            );
        })?;
        worker.check(move |worker| {
            let qpc = register_swipe_owner(worker)?;
            submit_swipe(worker, kind, 3, qpc);

            let down = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
            assert_eq!(down.target, target);
            assert_eq!(down.direction, Direction::Down);
            let up = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
            assert_eq!(up.target, target);
            assert_eq!(up.direction, Direction::Up);
            assert!(operations.try_recv().is_err());
            assert!(worker.try_recv_output().is_none());
            Ok(())
        })?;
    }
    Ok(())
}

#[test]
fn stale_swipe_drops_locally_and_a_fresh_later_swipe_still_runs()
-> Result<(), Box<dyn std::error::Error>> {
    const GRANT_QPC: u64 = 1_000;
    const QPC_FREQUENCY: u64 = 1_000;
    const NOW_QPC: u64 = GRANT_QPC + 300;

    let power = Arc::new(PowerState::default());
    let wakes = Arc::new(WakeEvents::new()?);
    let (called, operations) = sync_channel(2);
    let clock = Arc::new(AtomicU64::new(GRANT_QPC));
    let worker_clock = Arc::clone(&clock);
    let worker = start_input_worker_with_configuration(
        cancellation_configuration(),
        &power,
        &wakes,
        move |launch| {
            worker::run_with_native(
                launch,
                |_, _, _| MouseCheck::Allowed,
                |_, _| Ok(()),
                move |operation| match called.try_send(operation) {
                    Ok(()) | Err(TrySendError::Disconnected(_)) => Ok(()),
                    Err(error) => Err(io::Error::other(error)),
                },
                || Ok((worker_clock.load(Ordering::Acquire), QPC_FREQUENCY)),
            );
        },
    )?;
    worker.check(move |worker| {
        clock.store(NOW_QPC, Ordering::Release);
        register_swipe_owner_at(worker, NOW_QPC);
        submit_swipe(worker, BindingKind::SwipeLeft, 3, GRANT_QPC);
        submit_swipe(worker, BindingKind::SwipeRight, 4, NOW_QPC);

        let down = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        let up = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(
            (down.direction, up.direction),
            (Direction::Down, Direction::Up)
        );
        assert_eq!(down.target, key(0x1e));
        assert_eq!(up.target, down.target);
        assert!(worker.try_recv_output().is_none());
        Ok(())
    })?;
    Ok(())
}

#[test]
fn pointer_loss_during_swipe_probe_cancels_the_pulse_without_revoking_input()
-> Result<(), Box<dyn std::error::Error>> {
    const QPC: u64 = 1_000;
    const QPC_FREQUENCY: u64 = 1_000;

    let power = Arc::new(PowerState::default());
    let wakes = Arc::new(WakeEvents::new()?);
    let (probing, probe_entered) = sync_channel(1);
    let (resume, probe_resume) = sync_channel(1);
    let (called, operations) = sync_channel(2);
    let worker = start_input_worker_with_configuration(
        cancellation_configuration(),
        &power,
        &wakes,
        move |launch| {
            let mut wait_for_resume = true;
            worker::run_with_native(
                launch,
                |_, _, kind| {
                    assert_eq!(kind, TargetCheck::Foreground);
                    if std::mem::take(&mut wait_for_resume) {
                        let _ = probing.try_send(());
                        let _ = probe_resume.recv();
                    }
                    MouseCheck::Allowed
                },
                |_, _| Ok(()),
                move |operation| match called.try_send(operation) {
                    Ok(()) | Err(TrySendError::Disconnected(_)) => Ok(()),
                    Err(error) => Err(io::Error::other(error)),
                },
                || Ok((QPC, QPC_FREQUENCY)),
            );
        },
    )?;
    worker.check(move |worker| {
        register_swipe_owner_at(worker, QPC);
        submit_swipe(worker, BindingKind::SwipeLeft, 3, QPC);
        probe_entered.recv_timeout(WORKER_TEST_TIMEOUT)?;

        assert!(worker.try_submit_frame(Message::PointerLost {
            generation: 1,
            sequence: 4,
            connection_id: 1,
        }));
        assert!(worker.try_submit_frame(Message::PointerReady {
            generation: 1,
            sequence: 5,
            connection_id: 1,
            captured_qpc: QPC,
        }));
        submit_swipe(worker, BindingKind::SwipeRight, 6, QPC);
        resume.try_send(())?;

        let down = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        let up = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(down.direction, Direction::Down);
        assert_eq!(up.direction, Direction::Up);
        assert_eq!(down.target, key(0x1e));
        assert_eq!(up.target, down.target);
        assert!(worker.try_recv_output().is_none());
        Ok(())
    })?;
    Ok(())
}

#[test]
fn continuous_heartbeat_renewal_allows_native_down_on_the_first_probe()
-> Result<(), Box<dyn std::error::Error>> {
    for swipe in [false, true] {
        verify_heartbeat_during_probe(swipe, false)?;
    }
    Ok(())
}

#[test]
fn heartbeat_replacement_at_expiry_during_a_probe_revokes_without_inserting()
-> Result<(), Box<dyn std::error::Error>> {
    for swipe in [false, true] {
        verify_heartbeat_during_probe(swipe, true)?;
    }
    Ok(())
}

fn verify_heartbeat_during_probe(
    swipe: bool,
    lapsed: bool,
) -> Result<(), Box<dyn std::error::Error>> {
    const QPC: u64 = 1_000;
    const QPC_FREQUENCY: u64 = 1_000;
    let target = key(0x1e);

    let power = Arc::new(PowerState::default());
    let wakes = Arc::new(WakeEvents::new()?);
    let probe_count = Arc::new(AtomicU64::new(0));
    let worker_probe_count = Arc::clone(&probe_count);
    let (probing, probe_entered) = sync_channel(1);
    let (resume, probe_resume) = sync_channel(1);
    let (called, operations) = sync_channel(2);
    let configuration = if swipe {
        let actions = [Action::Held(target)];
        configuration(
            &[],
            &[(BindingKind::SwipeLeft, &actions)],
            false,
            false,
            false,
        )
    } else {
        configuration(&[&[Action::Held(target)]], &[], false, false, false)
    };
    let worker =
        start_input_worker_with_configuration(configuration, &power, &wakes, move |launch| {
            worker::run_with_native(
                launch,
                move |_, _, kind| {
                    if worker_probe_count.fetch_add(1, Ordering::Relaxed) == 0
                        && (probing.try_send(kind).is_err() || probe_resume.recv().is_err())
                    {
                        return MouseCheck::DeniedSession;
                    }
                    MouseCheck::Allowed
                },
                |_, _| Ok(()),
                move |operation| match called.try_send(operation) {
                    Ok(()) | Err(TrySendError::Disconnected(_)) => Ok(()),
                    Err(error) => Err(io::Error::other(error)),
                },
                || Ok((QPC, QPC_FREQUENCY)),
            );
        })?;
    worker.check(move |worker| {
        if swipe {
            register_swipe_owner_at(worker, QPC);
            submit_swipe(worker, BindingKind::SwipeLeft, 3, QPC);
        } else {
            assert!(worker.try_submit_frame(Message::Baseline {
                generation: 1,
                sequence: 1,
                connection_id: 1,
                captured_qpc: QPC,
            }));
            submit_held(worker, 2, 1, QPC);
        }
        assert_eq!(
            probe_entered.recv_timeout(WORKER_TEST_TIMEOUT)?,
            TargetCheck::Foreground
        );
        let previous = worker.control.lease_until_ms.load(Ordering::Acquire);
        // Exercise both sides of the publisher's expiry boundary without a real-time wait.
        worker.observe_lease(
            PowerLease {
                deadline_ms: previous + 200,
                epoch: 0,
            },
            if lapsed { previous } else { previous - 1 },
        );
        resume.try_send(())?;
        if lapsed {
            assert_eq!(recv_message(worker), Message::Revoke { generation: 1 });
            assert_eq!(recv_message(worker), Message::Grant { generation: 2 });
        } else {
            let down = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
            assert_eq!((down.direction, down.target), (Direction::Down, target));
            if !swipe {
                submit_held(worker, 3, 0, QPC);
            }
            let up = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
            assert_eq!((up.direction, up.target), (Direction::Up, target));
            assert!(worker.try_recv_output().is_none());
        }
        assert_eq!(probe_count.load(Ordering::Relaxed), 1, "swipe={swipe}");
        assert!(operations.try_recv().is_err());
        Ok(())
    })
}

#[test]
fn swipe_down_that_completes_after_focus_loss_is_released_before_regrant()
-> Result<(), Box<dyn std::error::Error>> {
    const QPC: u64 = 1_000;
    const QPC_FREQUENCY: u64 = 1_000;
    let target = key(0x1e);
    let power = Arc::new(PowerState::default());
    let wakes = Arc::new(WakeEvents::new()?);
    let (called, operations) = sync_channel(1);
    let (complete, completed) = sync_channel(1);
    let worker = start_swipe_worker(
        target,
        BindingKind::SwipeLeft,
        &power,
        &wakes,
        move |launch| {
            worker::run_with_native(
                launch,
                |_, _, _| MouseCheck::Allowed,
                |_, _| Ok(()),
                |operation| match called.try_send(operation) {
                    Ok(()) => completed.recv().unwrap_or(Ok(())),
                    Err(TrySendError::Disconnected(_)) => Ok(()),
                    Err(error) => Err(io::Error::other(error)),
                },
                || Ok((QPC, QPC_FREQUENCY)),
            );
        },
    )?;
    worker.check(move |worker| {
        register_swipe_owner_at(worker, QPC);
        submit_swipe(worker, BindingKind::SwipeLeft, 3, QPC);
        let down = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!((down.direction, down.target), (Direction::Down, target));

        worker.observe_focus(false, 1);
        worker.observe_focus(true, 2);
        complete.try_send(Ok(()))?;
        assert_eq!(recv_message(worker), Message::Revoke { generation: 1 });
        let up = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!((up.direction, up.target), (Direction::Up, target));
        assert!(worker.try_recv_output().is_none());

        complete.try_send(Ok(()))?;
        assert_eq!(recv_message(worker), Message::Grant { generation: 2 });
        assert!(operations.try_recv().is_err());
        Ok(())
    })
}

#[test]
fn swipe_up_failure_retries_the_release_before_settling() -> Result<(), Box<dyn std::error::Error>>
{
    let power = Arc::new(PowerState::default());
    let wakes = Arc::new(WakeEvents::new()?);
    let (called, operations) = sync_channel(3);
    let (fail_first_up, fail_up) = std::sync::mpsc::channel();
    let worker = start_swipe_worker(
        key(0x1e),
        BindingKind::SwipeLeft,
        &power,
        &wakes,
        move |launch| {
            let mut fail_up_once = true;
            worker::run_with_native(
                launch,
                |_, _, _| MouseCheck::Allowed,
                |_, _| Ok(()),
                move |operation| {
                    let _ = called.try_send(operation);
                    if operation.direction == Direction::Up && std::mem::take(&mut fail_up_once) {
                        let _ = fail_first_up.send(());
                        return Err(io::Error::other("injected first release failure"));
                    }
                    Ok(())
                },
                current_qpc,
            );
        },
    )?;
    worker.check(move |worker| {
        let qpc = register_swipe_owner(worker)?;
        submit_swipe(worker, BindingKind::SwipeLeft, 3, qpc);
        let down = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(down.direction, Direction::Down);
        let failed_up = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(failed_up.direction, Direction::Up);
        fail_up.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert!(matches!(
            recv_message(worker),
            Message::Error {
                reason: inputnext_delivery::wire::REASON_DELIVERY,
                ..
            }
        ));
        let retried_up = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(retried_up.direction, Direction::Up);
        assert_eq!(retried_up.target, down.target);
        Ok(())
    })?;
    Ok(())
}
