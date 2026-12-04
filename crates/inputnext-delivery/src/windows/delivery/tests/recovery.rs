use std::cell::Cell;
use std::io;
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::mpsc::{Receiver, TryRecvError, sync_channel};
use std::time::Duration;

use super::super::{DeliveryWorker, worker};
use super::{
    TestWorker, WORKER_TEST_TIMEOUT, configuration, recv_message,
    start_input_worker_with_configuration, submit_gesture,
};
use crate::windows::mouse_admission::MouseCheck;
use crate::windows::native::{WakeEvents, uptime_ms};
use crate::windows::power::PowerState;
use inputnext_delivery::wire::REASON_DELIVERY;
use inputnext_delivery::{
    Action, BindingKind, HeldUpdate, KeyCode, Message, Observation, Target, WheelAxis,
    WheelDirection,
};

const POINTER_QPC: u64 = 10_000;
const INITIAL_RETRY_DELAY_MS: u64 = 4;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
enum PointerOutput {
    Move,
    Scroll,
}

impl PointerOutput {
    fn frame(self, generation: u64, sequence: u64) -> Message {
        match self {
            Self::Move => Message::Move {
                generation,
                sequence,
                connection_id: 1,
                captured_qpc: POINTER_QPC,
                dx: 3,
                dy: -2,
                tap_token: 0,
            },
            Self::Scroll => Message::Scroll {
                generation,
                sequence,
                connection_id: 1,
                captured_qpc: POINTER_QPC,
                steps: 2,
                axis: WheelAxis::Vertical,
            },
        }
    }
}

fn start_recovery_worker(
    clock: &Arc<AtomicU64>,
) -> io::Result<(TestWorker, Receiver<PointerOutput>)> {
    let power = Arc::new(PowerState::default());
    let wakes = Arc::new(WakeEvents::new()?);
    let clock = Arc::clone(clock);
    let (called, calls) = sync_channel(8);
    let key = KeyCode::new(0x1e).unwrap_or_else(|_| panic!("the test scan code must be valid"));
    let worker = start_input_worker_with_configuration(
        configuration(
            &[],
            &[(BindingKind::SwipeLeft, &[Action::Held(Target::Key(key))])],
            true,
            true,
            false,
        ),
        &power,
        &wakes,
        move |launch| {
            let call_number = Cell::new(0);
            let send = |output| {
                called.try_send(output).map_err(io::Error::other)?;
                let number = call_number.get();
                call_number.set(number + 1);
                match number {
                    0 => Err(io::Error::from_raw_os_error(5)),
                    2 => Err(io::Error::from_raw_os_error(87)),
                    _ => Ok(()),
                }
            };
            worker::run_with_native_ports(
                launch,
                |_, _, _| MouseCheck::Allowed,
                |_, _| send(PointerOutput::Move),
                |_, _| send(PointerOutput::Scroll),
                |_| panic!("a frame admitted a key operation during retry"),
                || Ok((POINTER_QPC, 1_000)),
                || clock.load(Ordering::Acquire),
            );
        },
    )?;
    Ok((worker, calls))
}

fn register_pointer_owner(worker: &DeliveryWorker, generation: u64) {
    assert!(worker.try_submit_frame(Message::Baseline {
        generation,
        sequence: 1,
        connection_id: 1,
        captured_qpc: POINTER_QPC,
    }));
    assert!(worker.try_submit_frame(Message::PointerReady {
        generation,
        sequence: 2,
        connection_id: 1,
        captured_qpc: POINTER_QPC,
    }));
}

fn expect_error_and_regrant(worker: &DeliveryWorker, generation: u64, native_error: u32) {
    assert_eq!(
        recv_message(worker),
        Message::Error {
            reason: REASON_DELIVERY,
            native_error,
        }
    );
    assert_eq!(recv_message(worker), Message::Revoke { generation });
    assert_eq!(
        recv_message(worker),
        Message::Grant {
            generation: generation + 1,
        }
    );
}

fn verify_pointer_outputs_drop_during_retry(
    failing_output: PointerOutput,
) -> Result<(), Box<dyn std::error::Error>> {
    let clock = Arc::new(AtomicU64::new(uptime_ms()));
    let (worker, calls) = start_recovery_worker(&clock)?;

    worker.check(move |worker| {
        register_pointer_owner(worker, 1);
        assert!(worker.try_submit_frame(failing_output.frame(1, 3)));
        assert_eq!(calls.recv_timeout(WORKER_TEST_TIMEOUT)?, failing_output);
        expect_error_and_regrant(worker, 1, 5);

        register_pointer_owner(worker, 2);
        assert!(worker.try_submit_frame(PointerOutput::Move.frame(2, 3)));
        assert!(worker.try_submit_frame(PointerOutput::Scroll.frame(2, 4)));
        submit_gesture(worker, 5, BindingKind::SwipeLeft, 0, POINTER_QPC);
        // The stale frame follows the skipped actions. The next grant requires the skipped
        // pulse to have completed its allocated down without calling native delivery.
        assert!(worker.try_submit_frame(Message::PointerReady {
            generation: 2,
            sequence: 6,
            connection_id: 1,
            captured_qpc: POINTER_QPC - 1,
        }));
        expect_error_and_regrant(worker, 2, 0);
        assert_eq!(calls.try_recv(), Err(TryRecvError::Empty));
        Ok(())
    })
}

#[test]
fn failed_move_pauses_move_and_scroll() -> Result<(), Box<dyn std::error::Error>> {
    verify_pointer_outputs_drop_during_retry(PointerOutput::Move)
}

#[test]
fn failed_scroll_pauses_move_and_scroll() -> Result<(), Box<dyn std::error::Error>> {
    verify_pointer_outputs_drop_during_retry(PointerOutput::Scroll)
}

fn verify_pointer_output_ends_failure_streak(
    output: PointerOutput,
) -> Result<(), Box<dyn std::error::Error>> {
    let clock = Arc::new(AtomicU64::new(uptime_ms()));
    let (worker, calls) = start_recovery_worker(&clock)?;

    worker.check(move |worker| {
        register_pointer_owner(worker, 1);
        assert!(worker.try_submit_frame(output.frame(1, 3)));
        assert_eq!(calls.recv_timeout(WORKER_TEST_TIMEOUT)?, output);
        expect_error_and_regrant(worker, 1, 5);

        clock.fetch_add(INITIAL_RETRY_DELAY_MS, Ordering::Release);
        register_pointer_owner(worker, 2);
        assert!(worker.try_submit_frame(output.frame(2, 3)));
        assert_eq!(calls.recv_timeout(WORKER_TEST_TIMEOUT)?, output);
        assert!(worker.try_submit_frame(output.frame(2, 4)));
        assert_eq!(calls.recv_timeout(WORKER_TEST_TIMEOUT)?, output);
        expect_error_and_regrant(worker, 2, 87);

        // The second failure starts at the initial delay because a native output succeeded.
        clock.fetch_add(INITIAL_RETRY_DELAY_MS, Ordering::Release);
        register_pointer_owner(worker, 3);
        assert!(worker.try_submit_frame(output.frame(3, 3)));
        assert_eq!(calls.recv_timeout(WORKER_TEST_TIMEOUT)?, output);
        Ok(())
    })
}

#[test]
fn successful_move_ends_failure_streak() -> Result<(), Box<dyn std::error::Error>> {
    verify_pointer_output_ends_failure_streak(PointerOutput::Move)
}

#[test]
fn successful_scroll_ends_failure_streak() -> Result<(), Box<dyn std::error::Error>> {
    verify_pointer_output_ends_failure_streak(PointerOutput::Scroll)
}

#[test]
#[allow(
    clippy::too_many_lines,
    reason = "This end-to-end recovery test keeps the retry clock, queued observations, and native outcomes in one auditable timeline."
)]
fn retry_backoff_preserves_pending_snapshots_and_discards_optional_wheel_edges()
-> Result<(), Box<dyn std::error::Error>> {
    const QPC: u64 = 10_000;
    // Keep retry time deterministic until the scenario explicitly advances it.
    let clock = Arc::new(AtomicU64::new(0));
    let wakes = Arc::new(WakeEvents::new()?);
    let power = Arc::new(PowerState::default());
    let key_a = KeyCode::new(0x1e).unwrap_or_else(|_| panic!("valid test key"));
    let key_b = KeyCode::new(0x30).unwrap_or_else(|_| panic!("valid test key"));
    let configuration = configuration(
        &[
            &[Action::Held(Target::Key(key_a))],
            &[Action::Held(Target::Key(key_b))],
            &[Action::Wheel(WheelDirection::Up)],
        ],
        &[],
        true,
        true,
        false,
    );
    let (operations, observed_operations) = sync_channel(8);
    let (wheels, observed_wheels) = sync_channel(2);
    let first_snapshot_gate_armed = Arc::new(AtomicBool::new(false));
    let gate_armed = Arc::clone(&first_snapshot_gate_armed);
    let watch_second_snapshot = Arc::new(AtomicBool::new(false));
    let watch_snapshot = Arc::clone(&watch_second_snapshot);
    let (first_snapshot_started, first_snapshot_waiting) = sync_channel(1);
    let (resume_first_snapshot, first_snapshot_resumed) = sync_channel(1);
    let (unexpected_second_snapshot, second_snapshot_seen) = sync_channel(1);
    let qpc_calls = Arc::new(AtomicU64::new(0));
    let qpc_calls_for_worker = Arc::clone(&qpc_calls);
    let (move_calls, observed_moves) = sync_channel(1);
    let move_count = Arc::new(AtomicU64::new(0));
    let move_count_for_worker = Arc::clone(&move_count);
    let worker_clock = Arc::clone(&clock);
    let worker =
        start_input_worker_with_configuration(configuration, &power, &wakes, move |launch| {
            worker::run_with_native_ports(
                launch,
                |_, _, _| MouseCheck::Allowed,
                move |_, _| {
                    let attempt = move_count_for_worker.fetch_add(1, Ordering::AcqRel);
                    let _ = move_calls.try_send(());
                    if attempt == 0 {
                        Err(io::Error::from_raw_os_error(5))
                    } else {
                        Ok(())
                    }
                },
                |steps, axis| wheels.try_send((steps, axis)).map_err(io::Error::other),
                |operation| operations.try_send(operation).map_err(io::Error::other),
                move || {
                    let qpc_index = qpc_calls_for_worker.fetch_add(1, Ordering::AcqRel);
                    if gate_armed.load(Ordering::Acquire) && qpc_index == 1 {
                        let _ = first_snapshot_started.send(());
                        if first_snapshot_resumed.recv().is_err() {
                            return Err(io::Error::other("snapshot test gate closed"));
                        }
                    } else if watch_snapshot.load(Ordering::Acquire) {
                        let _ = unexpected_second_snapshot.try_send(qpc_index);
                    }
                    Ok((QPC, 1_000))
                },
                move || worker_clock.load(Ordering::Acquire),
            );
        })?;

    worker.check(move |worker| {
        register_pointer_owner(worker, 1);
        assert!(worker.try_submit_frame(PointerOutput::Move.frame(1, 3)));
        // The recovery worker's first Move attempt fails, causing a revoke and timed backoff.
        assert_eq!(
            recv_message(worker),
            Message::Error {
                reason: REASON_DELIVERY,
                native_error: 5,
            }
        );
        assert_eq!(recv_message(worker), Message::Revoke { generation: 1 });
        assert_eq!(recv_message(worker), Message::Grant { generation: 2 });
        assert!(observed_moves.try_recv().is_ok());
        assert!(observed_moves.try_recv().is_err());
        // Anchor the deterministic QPC fixture after generation admission. The baseline read
        // is index 0; with retry active the optional wheel is discarded without a clock read,
        // so index 1 is the first mandatory held snapshot.
        qpc_calls.store(0, Ordering::Release);
        first_snapshot_gate_armed.store(true, Ordering::Release);

        assert!(worker.try_submit_frame(Message::Baseline {
            generation: 2,
            sequence: 1,
            connection_id: 1,
            captured_qpc: QPC,
        }));
        // Wheel input is optional during the existing retry delay and must not be replayed later.
        assert!(worker.try_submit_frame(Message::Observation(Observation {
            generation: 2,
            sequence: 2,
            connection_id: 1,
            captured_qpc: QPC,
            held: HeldUpdate::Unchanged,
            wheel_edges: 1 << 2,
            gesture: None,
        })));
        assert!(worker.try_submit_frame(Message::Observation(Observation {
            generation: 2,
            sequence: 3,
            connection_id: 1,
            captured_qpc: QPC,
            held: HeldUpdate::Replace(1),
            wheel_edges: 0,
            gesture: None,
        })));
        first_snapshot_waiting.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert!(worker.try_submit_frame(Message::Observation(Observation {
            generation: 2,
            sequence: 4,
            connection_id: 1,
            captured_qpc: QPC,
            held: HeldUpdate::Replace(2),
            wheel_edges: 0,
            gesture: None,
        })));
        watch_second_snapshot.store(true, Ordering::Release);
        resume_first_snapshot.send(())?;

        // The first held snapshot creates a mandatory plan. The second must remain in FIFO
        // until that plan settles, rather than causing PlanStillActive and a generation revoke.
        let unexpected_qpc = second_snapshot_seen.recv_timeout(Duration::from_millis(100));
        assert!(
            unexpected_qpc.is_err(),
            "unexpected QPC observation: {unexpected_qpc:?}"
        );
        watch_second_snapshot.store(false, Ordering::Release);
        assert!(observed_operations.try_recv().is_err());
        assert!(observed_wheels.try_recv().is_err());

        clock.fetch_add(INITIAL_RETRY_DELAY_MS, Ordering::AcqRel);
        wakes.wake_delivery();
        let down_a = observed_operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(down_a.target, Target::Key(key_a));
        assert_eq!(down_a.direction, inputnext_delivery::Direction::Down);
        let up_a = observed_operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(up_a.target, Target::Key(key_a));
        assert_eq!(up_a.direction, inputnext_delivery::Direction::Up);
        let down_b = observed_operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(down_b.target, Target::Key(key_b));
        assert_eq!(down_b.direction, inputnext_delivery::Direction::Down);
        assert!(observed_wheels.try_recv().is_err());
        assert!(worker.try_recv_output().is_none());

        // Keep the native receiver alive through terminal cleanup and wait for the reducer to
        // confirm the final release. Otherwise the test could race Drop and fabricate an Up
        // failure after observing the successful Down callback.
        worker.request_terminal();
        worker.transport_drained();
        let up_b = observed_operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(up_b.target, Target::Key(key_b));
        assert_eq!(up_b.direction, inputnext_delivery::Direction::Up);
        assert_eq!(
            super::wait_for_handle(worker.thread_handle(), 2_000),
            windows_sys::Win32::Foundation::WAIT_OBJECT_0
        );
        Ok(())
    })
}
