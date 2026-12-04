use std::io;
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use std::sync::mpsc::{TrySendError, sync_channel};

use super::super::worker::{self, TargetCheck};
use super::super::{DeliveryWorker, WorkerLaunch};
use super::{
    TestWorker, WORKER_TEST_TIMEOUT, configuration, mouse_and_key_worker, publish_test_lease,
    recv_message, start_input_worker_with_configuration, submit_held,
};
use crate::windows::mouse_admission::{MouseCheck, MouseCheckKind};
use crate::windows::native::{WakeEvents, current_qpc};
use crate::windows::power::PowerState;
use inputnext_delivery::{
    Action, Direction, HeldUpdate, KeyCode, Message, MouseButton, Observation, Target,
    WheelDirection,
};
use windows_sys::Win32::Foundation::ERROR_ACCESS_DENIED;
use windows_sys::Win32::UI::WindowsAndMessaging::{PBT_APMRESUMEAUTOMATIC, PBT_APMSUSPEND};

fn key_worker(
    power: &Arc<PowerState>,
    wakes: &Arc<WakeEvents>,
    run: impl FnOnce(WorkerLaunch) + Send + 'static,
) -> io::Result<TestWorker> {
    let Ok(key) = KeyCode::new(0x1e) else {
        panic!("the test scan code must be valid");
    };
    start_input_worker_with_configuration(
        configuration(
            &[&[Action::Held(Target::Key(key))]],
            &[],
            false,
            false,
            false,
        ),
        power,
        wakes,
        run,
    )
}

fn submit_initial_press(worker: &DeliveryWorker) -> io::Result<()> {
    let (qpc, _) = current_qpc()?;
    assert!(worker.try_submit_frame(Message::Baseline {
        generation: 1,
        sequence: 1,
        connection_id: 1,
        captured_qpc: qpc
    }));
    assert!(worker.try_submit_frame(Message::Observation(Observation {
        generation: 1,
        sequence: 2,
        connection_id: 1,
        captured_qpc: qpc,
        held: HeldUpdate::Replace(1),
        wheel_edges: 0,
        gesture: None,
    })));
    Ok(())
}

fn submit_held_state(worker: &DeliveryWorker, sequence: u64, held_mask: u64) -> io::Result<()> {
    let (qpc, _) = current_qpc()?;
    submit_held(worker, sequence, held_mask, qpc);
    Ok(())
}

fn suspend_and_resume(power: &PowerState, wakes: &WakeEvents) {
    assert!(power.observe_notification(PBT_APMSUSPEND));
    assert!(power.observe_notification(PBT_APMRESUMEAUTOMATIC));
    wakes.wake_delivery();
}

#[test]
fn worker_rejects_down_when_power_changes_during_the_native_target_probe()
-> Result<(), Box<dyn std::error::Error>> {
    let power = Arc::new(PowerState::default());
    let wakes = Arc::new(WakeEvents::new()?);
    let (probe_started, probe_entered) = sync_channel(1);
    let (resume_probe, probe_resume) = sync_channel(1);
    let (called, operations) = sync_channel(2);
    let worker = key_worker(&power, &wakes, move |launch| {
        worker::run_with_native(
            launch,
            |_, _, kind| {
                assert_eq!(kind, TargetCheck::Foreground);
                if probe_started.try_send(()).is_ok() && probe_resume.recv().is_ok() {
                    MouseCheck::Allowed
                } else {
                    MouseCheck::DeniedSession
                }
            },
            |_, _| Ok(()),
            |operation| {
                let _ = called.try_send(operation);
                Ok(())
            },
            current_qpc,
        );
    })?;
    worker.check(move |worker| {
        submit_initial_press(worker)?;
        probe_entered.recv_timeout(WORKER_TEST_TIMEOUT)?;
        suspend_and_resume(&power, &wakes);
        publish_test_lease(worker, 0);
        resume_probe.try_send(())?;

        assert_eq!(recv_message(worker), Message::Revoke { generation: 1 });
        publish_test_lease(worker, 1);
        assert_eq!(recv_message(worker), Message::Grant { generation: 2 });
        assert!(operations.try_recv().is_err());
        Ok(())
    })
}

#[test]
fn worker_releases_a_late_down_and_retries_failed_up_before_regrant()
-> Result<(), Box<dyn std::error::Error>> {
    for mouse in [false, true] {
        verify_retry_after_late_down(mouse)?;
    }
    Ok(())
}

#[test]
fn failed_shared_target_up_keeps_release_debt_until_retry_before_regrant()
-> Result<(), Box<dyn std::error::Error>> {
    let power = Arc::new(PowerState::default());
    let wakes = Arc::new(WakeEvents::new()?);
    let (called, operations) = sync_channel(1);
    let (complete, completed) = sync_channel(1);
    let Ok(key) = KeyCode::new(0x1e) else {
        panic!("the test scan code must be valid");
    };
    let target = Target::Key(key);
    let configuration = configuration(
        &[&[Action::Held(target)], &[Action::Held(target)]],
        &[],
        false,
        false,
        false,
    );
    let worker =
        start_input_worker_with_configuration(configuration, &power, &wakes, move |launch| {
            worker::run_with_native(
                launch,
                |_, _, _| MouseCheck::Allowed,
                |_, _| Ok(()),
                |operation| {
                    called.send(operation).map_err(io::Error::other)?;
                    completed.recv().unwrap_or(Ok(()))
                },
                current_qpc,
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
        let activity = |sequence, held| {
            Message::Observation(Observation {
                generation: 1,
                sequence,
                connection_id: 1,
                captured_qpc: qpc,
                held: HeldUpdate::Replace(held),
                wheel_edges: 0,
                gesture: None,
            })
        };
        assert!(worker.try_submit_frame(activity(2, 1)));
        let down = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(down.target, target);
        assert_eq!(down.direction, Direction::Down);
        complete.send(Ok(()))?;

        // Queue another physical rule for this key while the Up is in flight.
        assert!(worker.try_submit_frame(activity(3, 0)));
        let up = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(up.target, target);
        assert_eq!(up.direction, Direction::Up);
        assert!(worker.try_submit_frame(activity(4, 2)));
        complete.send(Err(io::Error::from_raw_os_error(
            ERROR_ACCESS_DENIED.cast_signed(),
        )))?;
        assert!(matches!(
            recv_message(worker),
            Message::Error {
                native_error: ERROR_ACCESS_DENIED,
                ..
            }
        ));
        assert_eq!(recv_message(worker), Message::Revoke { generation: 1 });

        let retry = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(retry.target, target);
        assert_eq!(retry.direction, Direction::Up);
        assert!(worker.try_recv_output().is_none());
        complete.send(Ok(()))?;
        assert_eq!(recv_message(worker), Message::Grant { generation: 2 });
        assert!(operations.try_recv().is_err());
        Ok(())
    })
}

fn verify_retry_after_late_down(mouse: bool) -> Result<(), Box<dyn std::error::Error>> {
    let power = Arc::new(PowerState::default());
    let wakes = Arc::new(WakeEvents::new()?);
    let (called, operations) = sync_channel(1);
    let (complete, completed) = sync_channel(1);
    let run = move |launch| {
        worker::run_with_native(
            launch,
            |_, _, _| MouseCheck::Allowed,
            |_, _| Ok(()),
            |operation| {
                match called.try_send(operation) {
                    Ok(()) => (),
                    // The test has left the scenario. Let terminal cleanup settle any debt.
                    Err(TrySendError::Disconnected(_)) => return Ok(()),
                    Err(error) => return Err(io::Error::other(error)),
                }
                completed.recv().unwrap_or(Ok(()))
            },
            current_qpc,
        );
    };
    let worker = if mouse {
        mouse_and_key_worker(&power, &wakes, run)?
    } else {
        key_worker(&power, &wakes, run)?
    };
    worker.check(move |worker| {
        submit_initial_press(worker)?;
        let down = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(down.direction, Direction::Down);
        assert_eq!(down.target.is_mouse(), mouse);

        suspend_and_resume(&power, &wakes);
        publish_test_lease(worker, 1);
        complete.try_send(Ok(()))?;
        assert_eq!(recv_message(worker), Message::Revoke { generation: 1 });
        let up = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(up.direction, Direction::Up);
        assert_eq!(up.target, down.target);
        complete.try_send(Err(io::Error::from_raw_os_error(
            ERROR_ACCESS_DENIED.cast_signed(),
        )))?;
        assert!(matches!(
            recv_message(worker),
            Message::Error {
                native_error: ERROR_ACCESS_DENIED,
                ..
            }
        ));

        let retry = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(retry.direction, Direction::Up);
        assert_eq!(retry.target, down.target);
        assert!(worker.try_recv_output().is_none());
        complete.try_send(Ok(()))?;
        assert_eq!(recv_message(worker), Message::Grant { generation: 2 });
        Ok(())
    })
}

#[test]
fn held_mouse_loss_is_polled_without_controller_frames_and_remains_local()
-> Result<(), Box<dyn std::error::Error>> {
    let power = Arc::new(PowerState::default());
    let wakes = Arc::new(WakeEvents::new()?);
    let held_allowed = Arc::new(AtomicBool::new(true));
    let session_allowed = Arc::new(AtomicBool::new(true));
    let held_check = Arc::clone(&held_allowed);
    let session_check = Arc::clone(&session_allowed);
    let (called, operations) = sync_channel(4);
    let worker = mouse_and_key_worker(&power, &wakes, move |launch| {
        worker::run_with_native(
            launch,
            move |_, _, kind| match kind {
                TargetCheck::Mouse(MouseCheckKind::Held)
                    if !session_check.load(Ordering::Acquire) =>
                {
                    MouseCheck::DeniedSession
                }
                TargetCheck::Mouse(MouseCheckKind::Held) if !held_check.load(Ordering::Acquire) => {
                    MouseCheck::DeniedLocally
                }
                _ => MouseCheck::Allowed,
            },
            |_, _| Ok(()),
            |operation| match called.try_send(operation) {
                Ok(()) | Err(TrySendError::Disconnected(_)) => Ok(()),
                Err(error) => Err(io::Error::other(error)),
            },
            current_qpc,
        );
    })?;

    worker.check(move |worker| {
        submit_initial_press(worker)?;
        let down = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(
            down.target,
            Target::Mouse(
                MouseButton::from_id(1)
                    .unwrap_or_else(|| { panic!("the left mouse button id must be valid") })
            )
        );
        assert_eq!(down.direction, Direction::Down);

        // No activity frame follows this change: the existing worker wait cadence must detect it.
        held_allowed.store(false, Ordering::Release);
        let up = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(up.target, down.target);
        assert_eq!(up.direction, Direction::Up);
        assert!(worker.try_recv_output().is_none());

        // Returning eligibility does not restart the still-held, locally suppressed button.
        held_allowed.store(true, Ordering::Release);
        // A following keyboard down proves the worker processed the frame and retained the grant.
        submit_held_state(worker, 3, 0b11)?;
        let key_down = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(
            key_down.target,
            Target::Key(
                KeyCode::new(0x1e)
                    .unwrap_or_else(|_| { panic!("the test scan code must be valid") })
            )
        );
        assert_eq!(key_down.direction, Direction::Down);

        // A neutral reading releases suppression; a later fresh press is admitted again.
        submit_held_state(worker, 4, 0b10)?;
        submit_held_state(worker, 5, 0b11)?;
        let fresh_mouse_down = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(fresh_mouse_down.target, down.target);
        assert_eq!(fresh_mouse_down.direction, Direction::Down);

        // A verified session denial uses the existing whole-generation revoke path.
        session_allowed.store(false, Ordering::Release);
        assert_eq!(recv_message(worker), Message::Revoke { generation: 1 });
        let mouse_up = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(mouse_up.target, down.target);
        assert_eq!(mouse_up.direction, Direction::Up);
        // Releases follow reverse successful insertion order: mouse was inserted after the key.
        let keyboard_up = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(keyboard_up.target, key_down.target);
        assert_eq!(keyboard_up.direction, Direction::Up);
        Ok(())
    })
}

#[test]
fn reset_between_loop_and_native_admission_cancels_held_and_wheel_actions()
-> Result<(), Box<dyn std::error::Error>> {
    for wheel_action in [false, true] {
        const QPC: u64 = 10_000;
        let power = Arc::new(PowerState::default());
        let wakes = Arc::new(WakeEvents::new()?);
        let key = KeyCode::new(0x1e).unwrap_or_else(|_| panic!("the test scan code must be valid"));
        let route = if wheel_action {
            Action::Wheel(WheelDirection::Up)
        } else {
            Action::Held(Target::Key(key))
        };
        let configuration = configuration(&[&[route]], &[], false, wheel_action, false);
        let qpc_calls = Arc::new(AtomicUsize::new(0));
        let call_count = Arc::clone(&qpc_calls);
        let (admission_started, admission_waiting) = sync_channel(1);
        let (resume_admission, admission_resumed) = sync_channel(1);
        let (probe_calls, probes) = sync_channel(1);
        let (native_calls, natives) = sync_channel(1);
        let worker =
            start_input_worker_with_configuration(configuration, &power, &wakes, move |launch| {
                worker::run_with_native_ports(
                    launch,
                    |_, _, _| {
                        let _ = probe_calls.try_send(());
                        MouseCheck::Allowed
                    },
                    |_, _| Ok(()),
                    |_, _| {
                        let _ = native_calls.try_send(());
                        Ok(())
                    },
                    |_| {
                        let _ = native_calls.try_send(());
                        Ok(())
                    },
                    move || {
                        if call_count.fetch_add(1, Ordering::AcqRel) == 3 {
                            let _ = admission_started.send(());
                            if admission_resumed.recv().is_err() {
                                return Err(io::Error::other("test admission gate closed"));
                            }
                        }
                        Ok((QPC, 1_000))
                    },
                    crate::windows::native::uptime_ms,
                );
            })?;

        worker.check(move |worker| {
            assert!(worker.try_submit_frame(Message::Baseline {
                generation: 1,
                sequence: 1,
                connection_id: 1,
                captured_qpc: QPC,
            }));
            assert!(worker.try_submit_frame(Message::Observation(Observation {
                generation: 1,
                sequence: 2,
                connection_id: 1,
                captured_qpc: QPC,
                held: if wheel_action {
                    HeldUpdate::Unchanged
                } else {
                    HeldUpdate::Replace(1)
                },
                wheel_edges: u64::from(wheel_action),
                gesture: None,
            })));
            admission_waiting.recv_timeout(WORKER_TEST_TIMEOUT)?;

            // The loop has already swapped reset_generation and sampled its top-level state.
            // A reset arriving before the action's first admission snapshot must still win.
            worker.request_reset_generation(1);
            resume_admission.send(())?;
            assert_eq!(recv_message(worker), Message::Revoke { generation: 1 });
            assert_eq!(recv_message(worker), Message::Grant { generation: 2 });
            assert!(probes.try_recv().is_err());
            assert!(natives.try_recv().is_err());
            Ok(())
        })?;
    }
    Ok(())
}
