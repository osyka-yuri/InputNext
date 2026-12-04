use std::io;
use std::sync::Arc;
use std::sync::atomic::Ordering;
use std::sync::mpsc::{Receiver, sync_channel};
use std::thread;
use std::time::Duration;

use super::super::{Control, DeliveryWorker, IngressState, QueuedFrame, WorkerLaunch, worker};
use super::{WORKER_TEST_TIMEOUT, configuration, start_input_worker_with_configuration};
use crate::windows::mouse_admission::MouseCheck;
use crate::windows::native::WakeEvents;
use crate::windows::power::{PowerLease, PowerState};
use inputnext_delivery::{
    Action, BindingKind, Direction, Gesture, HeldUpdate, KeyCode, Message, Observation, Operation,
    Target, WheelAxis, WheelDirection,
};
use windows_sys::Win32::UI::WindowsAndMessaging::PBT_APMRESUMEAUTOMATIC;

fn worker_with_one_slot() -> io::Result<(DeliveryWorker, Receiver<QueuedFrame>)> {
    worker_with_queue_capacity(1)
}

fn worker_with_queue_capacity(
    capacity: usize,
) -> io::Result<(DeliveryWorker, Receiver<QueuedFrame>)> {
    let (sender, receiver) = sync_channel(capacity);
    let (_start_sender, start_receiver) = sync_channel(1);
    let (_output_sender, output_receiver) = sync_channel(1);
    let control = Arc::new(Control::new(
        Arc::new(PowerState::default()),
        Arc::new(WakeEvents::new()?),
    ));
    let worker = DeliveryWorker {
        sender,
        start_receiver,
        output_receiver,
        control,
        ingress: std::cell::RefCell::new(IngressState {
            generation: 1,
            sequence: 0,
            connections: {
                let mut connections = [0; inputnext_delivery::delivery::MAX_CONNECTIONS];
                connections[0] = 10;
                connections
            },
            pointer_owner: 10,
        }),
        thread: None,
    };
    Ok((worker, receiver))
}

#[test]
fn a_full_frame_queue_requests_one_revoke_for_the_rejected_frame() -> io::Result<()> {
    let (worker, receiver) = worker_with_one_slot()?;
    let frame = |sequence| Message::Retire {
        generation: 1,
        sequence,
        connection_id: 1,
    };
    assert!(worker.try_submit_frame(frame(1)));
    assert_eq!(worker.control.revoke_epoch.load(Ordering::Acquire), 0);
    assert!(worker.try_submit_frame(Message::Move {
        generation: 1,
        sequence: 2,
        connection_id: 1,
        captured_qpc: 100,
        dx: 1,
        dy: 0,
        tap_token: 0,
    }));
    assert_eq!(worker.control.queued_motion.load(Ordering::Acquire), 0);
    assert_eq!(worker.control.revoke_epoch.load(Ordering::Acquire), 0);

    assert!(!worker.try_submit_frame(frame(3)));
    assert_eq!(worker.control.revoke_epoch.load(Ordering::Acquire), 1);
    assert_eq!(
        receiver.try_recv().map(|queued| queued.message),
        Ok(frame(1))
    );
    assert!(worker.try_submit_frame(frame(4)));
    assert_eq!(worker.control.revoke_epoch.load(Ordering::Acquire), 1);
    assert_eq!(
        receiver.try_recv().map(|queued| queued.message),
        Ok(frame(4))
    );
    Ok(())
}

#[test]
fn pointer_and_scroll_motion_share_a_bounded_queue_quota() -> io::Result<()> {
    let (worker, receiver) = worker_with_queue_capacity(8)?;
    let motion = |sequence| {
        if sequence % 2 == 0 {
            Message::Scroll {
                generation: 1,
                sequence,
                connection_id: 10,
                captured_qpc: 100,
                steps: 1,
                axis: WheelAxis::Vertical,
            }
        } else {
            Message::Move {
                generation: 1,
                sequence,
                connection_id: 10,
                captured_qpc: 100,
                dx: 1,
                dy: -1,
                tap_token: 0,
            }
        }
    };
    for sequence in 1..=4 {
        assert!(worker.try_submit_frame(motion(sequence)));
    }
    assert_eq!(worker.control.queued_motion.load(Ordering::Acquire), 4);
    assert!(worker.try_submit_frame(motion(5)));
    assert_eq!(worker.control.queued_motion.load(Ordering::Acquire), 4);
    assert_eq!(worker.control.revoke_epoch.load(Ordering::Acquire), 0);

    let first = receiver.try_recv().map_err(io::Error::other)?;
    worker.control.message_dequeued(&first.message);
    assert_eq!(worker.control.queued_motion.load(Ordering::Acquire), 3);
    assert!(worker.try_submit_frame(motion(6)));
    assert_eq!(worker.control.queued_motion.load(Ordering::Acquire), 4);
    Ok(())
}

#[test]
fn pointer_loss_cancels_waiting_motion_and_preserves_discrete_fifo() -> io::Result<()> {
    let (worker, receiver) = worker_with_queue_capacity(8)?;
    let movement = |sequence| Message::Move {
        generation: 1,
        sequence,
        connection_id: 10,
        captured_qpc: 100,
        dx: 1,
        dy: 0,
        tap_token: 0,
    };
    let activity = held_observation(2, 10, 101, HeldUpdate::Replace(1));
    let loss = Message::PointerLost {
        generation: 1,
        sequence: 3,
        connection_id: 10,
    };
    for message in [movement(1), activity.clone(), loss.clone(), movement(4)] {
        assert!(worker.try_submit_frame(message));
    }
    let cancelled = receiver.try_recv().map_err(io::Error::other)?;
    assert_eq!(cancelled.message, movement(1));
    assert!(
        !worker
            .control
            .pointer_epoch_is_current(cancelled.pointer_epoch)
    );
    worker.control.message_dequeued(&cancelled.message);
    assert_eq!(
        receiver.try_recv().map(|queued| queued.message),
        Ok(activity)
    );
    assert_eq!(receiver.try_recv().map(|queued| queued.message), Ok(loss));
    let fresh = receiver.try_recv().map_err(io::Error::other)?;
    assert_eq!(fresh.message, movement(4));
    assert!(worker.control.pointer_epoch_is_current(fresh.pointer_epoch));
    worker.control.message_dequeued(&fresh.message);
    assert_eq!(worker.control.queued_motion.load(Ordering::Acquire), 0);
    assert_eq!(worker.control.revoke_epoch.load(Ordering::Acquire), 0);
    Ok(())
}

#[test]
fn a_full_queue_drops_an_unadmitted_pulse_without_revoking_held_input() -> io::Result<()> {
    let (worker, receiver) = worker_with_one_slot()?;
    let retire = Message::Retire {
        generation: 1,
        sequence: 1,
        connection_id: 10,
    };
    let pulse = gesture_observation(2, 10, BindingKind::SwipeLeft);
    assert!(worker.try_submit_frame(retire.clone()));
    assert!(worker.try_submit_frame(pulse));
    assert_eq!(worker.control.revoke_epoch.load(Ordering::Acquire), 0);
    assert_eq!(receiver.try_recv().map(|frame| frame.message), Ok(retire));
    Ok(())
}

#[test]
fn stale_mandatory_frame_on_a_full_queue_does_not_revoke_current_delivery() -> io::Result<()> {
    let (worker, receiver) = worker_with_one_slot()?;
    let retire = Message::Retire {
        generation: 1,
        sequence: 1,
        connection_id: 10,
    };
    assert!(worker.try_submit_frame(retire.clone()));

    // A duplicate mandatory frame is already obsolete. It must be discarded before checking
    // queue saturation, which otherwise would revoke the current delivery generation.
    assert!(worker.try_submit_frame(retire.clone()));
    assert_eq!(worker.control.revoke_epoch.load(Ordering::Acquire), 0);
    assert_eq!(
        worker.control.pointer_epoch.load(Ordering::Acquire),
        1,
        "only the accepted retirement invalidates pointer work"
    );
    assert_eq!(receiver.try_recv().map(|frame| frame.message), Ok(retire));
    assert!(receiver.try_recv().is_err());
    Ok(())
}

#[test]
fn full_queue_drops_wheel_only_and_mixed_optional_observations() -> io::Result<()> {
    for gesture in [
        None,
        Some(Gesture {
            kind: BindingKind::SwipeLeft,
            tap_token: 0,
        }),
    ] {
        let (worker, receiver) = worker_with_one_slot()?;
        let retire = Message::Retire {
            generation: 1,
            sequence: 1,
            connection_id: 10,
        };
        assert!(worker.try_submit_frame(retire.clone()));
        let optional = Message::Observation(Observation {
            generation: 1,
            sequence: 2,
            connection_id: 10,
            captured_qpc: 100,
            held: HeldUpdate::Unchanged,
            wheel_edges: 1,
            gesture,
        });
        assert!(worker.try_submit_frame(optional));
        assert_eq!(worker.control.revoke_epoch.load(Ordering::Acquire), 0);
        assert_eq!(receiver.try_recv().map(|frame| frame.message), Ok(retire));
        assert!(receiver.try_recv().is_err());
    }
    Ok(())
}

#[test]
fn pointer_loss_cancels_waiting_contact_pulses_without_using_the_motion_quota() -> io::Result<()> {
    let (worker, receiver) = worker_with_queue_capacity(8)?;
    let pulse = |sequence| gesture_observation(sequence, 10, BindingKind::SwipeLeft);
    assert!(worker.try_submit_frame(pulse(1)));
    let waiting = receiver.try_recv().map_err(io::Error::other)?;
    assert_eq!(worker.control.queued_motion.load(Ordering::Acquire), 0);
    assert_eq!(waiting.pointer_epoch, 0);

    assert!(worker.try_submit_frame(pulse(2)));
    let loss = Message::PointerLost {
        generation: 1,
        sequence: 3,
        connection_id: 10,
    };
    assert!(worker.try_submit_frame(loss));
    let cancelled = receiver.try_recv().map_err(io::Error::other)?;
    assert_eq!(cancelled.message, pulse(2));
    assert!(
        !worker
            .control
            .pointer_epoch_is_current(cancelled.pointer_epoch)
    );
    assert_eq!(
        receiver.try_recv().map(|frame| frame.message),
        Ok(Message::PointerLost {
            generation: 1,
            sequence: 3,
            connection_id: 10,
        })
    );
    assert_eq!(worker.control.queued_motion.load(Ordering::Acquire), 0);
    assert_eq!(worker.control.revoke_epoch.load(Ordering::Acquire), 0);
    Ok(())
}

#[test]
fn stale_gesture_does_not_discard_a_combined_held_replacement() -> io::Result<()> {
    let (worker, receiver) = worker_with_queue_capacity(4)?;
    let mut combined = held_observation(1, 10, 100, HeldUpdate::Replace(1));
    let Message::Observation(ref mut observation) = combined else {
        unreachable!();
    };
    observation.gesture = Some(Gesture {
        kind: BindingKind::SwipeLeft,
        tap_token: 0,
    });
    assert!(worker.try_submit_frame(combined));
    assert!(worker.try_submit_frame(Message::PointerLost {
        generation: 1,
        sequence: 2,
        connection_id: 10,
    }));

    let queued = receiver.try_recv().map_err(io::Error::other)?;
    assert!(
        !worker
            .control
            .pointer_epoch_is_current(queued.pointer_epoch)
    );
    let Message::Observation(observation) = queued.message else {
        unreachable!();
    };
    assert_eq!(observation.held, HeldUpdate::Replace(1));
    assert_eq!(
        observation.gesture,
        Some(Gesture {
            kind: BindingKind::SwipeLeft,
            tap_token: 0,
        })
    );

    assert_eq!(
        receiver.try_recv().map(|queued| queued.message),
        Ok(Message::PointerLost {
            generation: 1,
            sequence: 2,
            connection_id: 10,
        })
    );
    Ok(())
}

#[test]
fn stale_gesture_is_removed_while_its_combined_held_replacement_is_delivered()
-> Result<(), Box<dyn std::error::Error>> {
    const QPC: u64 = 10_000;
    let power = Arc::new(PowerState::default());
    let wakes = Arc::new(WakeEvents::new()?);
    let (operations, observed_operations) = sync_channel(4);
    let (wheels, observed_wheels) = sync_channel(4);
    let held_key =
        KeyCode::new(0x3f).unwrap_or_else(|_| panic!("the test scan code must be valid"));
    let worker = start_input_worker_with_configuration(
        configuration(
            &[&[Action::Held(Target::Key(held_key))]],
            &[(
                BindingKind::SwipeLeft,
                &[Action::Wheel(WheelDirection::Down)],
            )],
            true,
            false,
            false,
        ),
        &power,
        &wakes,
        move |launch| {
            run_ingress_worker(launch, operations, wheels);
        },
    )?;

    worker.check(move |worker| {
        assert!(worker.try_submit_frame(Message::Baseline {
            generation: 1,
            sequence: 1,
            connection_id: 1,
            captured_qpc: QPC,
        }));
        assert!(worker.try_submit_frame(Message::PointerReady {
            generation: 1,
            sequence: 2,
            connection_id: 1,
            captured_qpc: QPC,
        }));
        // The ingress tracker and worker queue establish these baselines before this observation.
        let observation = Observation {
            generation: 1,
            sequence: 3,
            connection_id: 1,
            captured_qpc: QPC,
            held: HeldUpdate::Replace(1),
            wheel_edges: 0,
            gesture: Some(Gesture {
                kind: BindingKind::SwipeLeft,
                tap_token: 0,
            }),
        };
        assert!(worker.try_submit_frame(Message::Observation(observation)));
        assert!(worker.try_submit_frame(Message::PointerLost {
            generation: 1,
            sequence: 4,
            connection_id: 1,
        }));

        let delivered = observed_operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(delivered.direction, Direction::Down);
        assert_eq!(delivered.target, Target::Key(held_key));
        thread::sleep(Duration::from_millis(20));
        assert!(observed_operations.try_recv().is_err());
        assert!(observed_wheels.try_recv().is_err());
        Ok(())
    })
}

fn run_ingress_worker(
    launch: WorkerLaunch,
    operations: std::sync::mpsc::SyncSender<Operation>,
    wheels: std::sync::mpsc::SyncSender<(i16, WheelAxis)>,
) {
    worker::run_with_native_ports(
        launch,
        |_, _, _| MouseCheck::Allowed,
        |_, _| Ok(()),
        move |steps, axis| match wheels.try_send((steps, axis)) {
            Ok(()) | Err(std::sync::mpsc::TrySendError::Disconnected(_)) => Ok(()),
            Err(error) => Err(io::Error::other(error)),
        },
        move |operation| match operations.try_send(operation) {
            Ok(()) | Err(std::sync::mpsc::TrySendError::Disconnected(_)) => Ok(()),
            Err(error) => Err(io::Error::other(error)),
        },
        || Ok((10_000, 1_000)),
        super::super::uptime_ms,
    );
}

#[test]
fn lease_renewal_at_expiry_revokes_the_old_generation() -> io::Result<()> {
    let (worker, _receiver) = worker_with_one_slot()?;
    worker.observe_lease(
        PowerLease {
            deadline_ms: 300,
            epoch: 0,
        },
        100,
    );
    worker.observe_lease(
        PowerLease {
            deadline_ms: 400,
            epoch: 0,
        },
        299,
    );
    assert_eq!(worker.control.revoke_epoch.load(Ordering::Acquire), 0);

    worker.observe_lease(
        PowerLease {
            deadline_ms: 650,
            epoch: 0,
        },
        400,
    );
    assert_eq!(worker.control.revoke_epoch.load(Ordering::Acquire), 1);
    assert_eq!(worker.control.lease_until_ms.load(Ordering::Acquire), 650);
    Ok(())
}

#[test]
fn a_stale_lease_cannot_be_published_after_the_power_epoch_advances() -> io::Result<()> {
    let (worker, _receiver) = worker_with_one_slot()?;
    worker
        .control
        .power
        .observe_notification(PBT_APMRESUMEAUTOMATIC);

    worker.observe_lease(
        PowerLease {
            deadline_ms: 10_000,
            epoch: 0,
        },
        100,
    );
    assert_eq!(worker.control.lease_until_ms.load(Ordering::Acquire), 0);
    assert_eq!(worker.control.lease_epoch.load(Ordering::Acquire), 0);

    worker.observe_lease(
        PowerLease {
            deadline_ms: 10_000,
            epoch: 1,
        },
        101,
    );
    assert_eq!(
        worker.control.lease_until_ms.load(Ordering::Acquire),
        10_000
    );
    assert_eq!(worker.control.lease_epoch.load(Ordering::Acquire), 1);
    Ok(())
}

fn held_observation(
    sequence: u64,
    connection_id: u64,
    captured_qpc: u64,
    held: HeldUpdate,
) -> Message {
    Message::Observation(Observation {
        generation: 1,
        sequence,
        connection_id,
        captured_qpc,
        held,
        wheel_edges: 0,
        gesture: None,
    })
}

fn gesture_observation(sequence: u64, connection_id: u64, kind: BindingKind) -> Message {
    Message::Observation(Observation {
        generation: 1,
        sequence,
        connection_id,
        captured_qpc: 100,
        held: HeldUpdate::Unchanged,
        wheel_edges: 0,
        gesture: Some(Gesture { kind, tap_token: 0 }),
    })
}
