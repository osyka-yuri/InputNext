use std::io;
use std::os::windows::io::{AsRawHandle, BorrowedHandle, FromRawHandle, OwnedHandle};
use std::sync::Arc;
use std::sync::atomic::{AtomicU64, Ordering};
use std::time::Duration;

use super::super::native::WakeEvents;
use super::super::power::{PowerLease, PowerState};
use super::worker;
use super::{DeliveryWorker, IngressState, WorkerLaunch, WorkerOutput, uptime_ms};
use inputnext_delivery::{
    Action, Binding, BindingKind, Gesture, HeldUpdate, KeyCode, Message, MouseButton, Observation,
    SessionConfiguration, Target,
};
use windows_sys::Win32::Foundation::WAIT_OBJECT_0;
use windows_sys::Win32::System::Threading::{
    OpenProcess, PROCESS_QUERY_LIMITED_INFORMATION, PROCESS_SYNCHRONIZE, WaitForSingleObject,
};

mod discrete;
mod gestures;
mod ingress;
mod lifecycle;
mod pointer;
mod recovery;
mod swipes;

const WORKER_TEST_TIMEOUT: Duration = Duration::from_secs(2);

struct TestWorker(DeliveryWorker);

impl TestWorker {
    fn check(
        mut self,
        scenario: impl FnOnce(&DeliveryWorker) -> Result<(), Box<dyn std::error::Error>>,
    ) -> Result<(), Box<dyn std::error::Error>> {
        // The scenario owns its channel endpoints. They close before either cleanup path joins.
        scenario(&self.0)?;
        assert!(self.stop());
        Ok(())
    }

    fn stop(&mut self) -> bool {
        let worker = &mut self.0;
        if worker.thread.is_none() {
            return true;
        }
        worker.request_terminal();
        worker.transport_drained();
        if wait_for_handle(worker.thread_handle(), 2_000) != WAIT_OBJECT_0 {
            return false;
        }
        worker.join_after_cleanup();
        true
    }
}

impl Drop for TestWorker {
    fn drop(&mut self) {
        let _ = self.stop();
    }
}

#[allow(
    clippy::large_types_passed_by_value,
    reason = "The test transfers the immutable fixed-size session catalogue into its worker."
)]
fn start_input_worker_with_configuration(
    configuration: SessionConfiguration,
    power: &Arc<PowerState>,
    wakes: &Arc<WakeEvents>,
    run: impl FnOnce(WorkerLaunch) + Send + 'static,
) -> io::Result<TestWorker> {
    let expected_configuration = configuration.clone();
    let test_worker = TestWorker(DeliveryWorker::start_with_configuration_and_runner(
        configuration,
        format!(
            "Local\\InputNext.Delivery.test.{}.{}",
            std::process::id(),
            unique_suffix()
        ),
        std::process::id(),
        current_process_handle()?,
        Vec::new(),
        Arc::clone(wakes),
        Arc::clone(power),
        run,
    )?);
    let worker = &test_worker.0;
    assert_eq!(
        worker.wait_started(uptime_deadline())?,
        Ok(expected_configuration)
    );
    worker.observe_focus(true, 0);
    publish_test_lease(worker, 0);
    assert_eq!(recv_message(worker), Message::Grant { generation: 1 });
    Ok(test_worker)
}

#[test]
#[allow(
    clippy::expect_used,
    reason = "This startup fixture uses fixed values from the validated input catalogues."
)]
fn worker_startup_reports_the_installed_ordered_configuration()
-> Result<(), Box<dyn std::error::Error>> {
    let f5 = Action::Held(Target::Key(KeyCode::new(0x3f).expect("valid F5 scan code")));
    let a = Action::Held(Target::Key(KeyCode::new(0x1e).expect("valid A scan code")));
    let right_mouse = Action::Held(Target::Mouse(
        MouseButton::from_id(2).expect("valid right mouse button"),
    ));
    let configuration = configuration(
        &[
            &[f5],
            &[Action::Wheel(inputnext_delivery::WheelDirection::Right)],
            &[a],
            &[right_mouse],
        ],
        &[],
        true,
        true,
        false,
    );
    let power = Arc::new(PowerState::default());
    let wakes = Arc::new(WakeEvents::new()?);
    let mut worker =
        start_input_worker_with_configuration(configuration, &power, &wakes, |launch| {
            worker::run_with_native(
                launch,
                |_, _, _| crate::windows::mouse_admission::MouseCheck::Allowed,
                |_, _| Ok(()),
                |_| Ok(()),
                crate::windows::native::current_qpc,
            );
        })?;
    assert!(worker.stop());
    Ok(())
}

fn mouse_and_key_worker(
    power: &Arc<PowerState>,
    wakes: &Arc<WakeEvents>,
    run: impl FnOnce(WorkerLaunch) + Send + 'static,
) -> io::Result<TestWorker> {
    let Some(left) = MouseButton::from_id(1) else {
        panic!("the left mouse button id must be valid");
    };
    let Ok(key) = KeyCode::new(0x1e) else {
        panic!("the test scan code must be valid");
    };
    start_input_worker_with_configuration(
        configuration(
            &[
                &[Action::Held(Target::Mouse(left))],
                &[Action::Held(Target::Key(key))],
            ],
            &[],
            true,
            false,
            false,
        ),
        power,
        wakes,
        run,
    )
}

fn publish_test_lease(worker: &DeliveryWorker, epoch: u64) {
    let now = uptime_ms();
    worker.observe_lease(
        PowerLease {
            deadline_ms: now + 60_000,
            epoch,
        },
        now,
    );
}

fn recv_message(worker: &DeliveryWorker) -> Message {
    let deadline = uptime_deadline();
    loop {
        if let Some(WorkerOutput::Message(message)) = worker.try_recv_output() {
            return message;
        }
        let wait = u32::try_from(deadline.saturating_sub(uptime_ms())).unwrap_or(0);
        assert_eq!(
            wait_for_handle(worker.control.wakes.supervisor(), wait),
            WAIT_OBJECT_0
        );
    }
}

pub(super) fn submit_held(
    worker: &DeliveryWorker,
    sequence: u64,
    physical_binding_mask: u64,
    qpc: u64,
) {
    assert!(worker.try_submit_frame(Message::Observation(Observation {
        generation: 1,
        sequence,
        connection_id: 1,
        captured_qpc: qpc,
        held: HeldUpdate::Replace(physical_binding_mask),
        wheel_edges: 0,
        gesture: None,
    })));
}

pub(super) fn submit_wheel_edges(worker: &DeliveryWorker, sequence: u64, edges: u64, qpc: u64) {
    assert!(worker.try_submit_frame(Message::Observation(Observation {
        generation: 1,
        sequence,
        connection_id: 1,
        captured_qpc: qpc,
        held: HeldUpdate::Unchanged,
        wheel_edges: edges,
        gesture: None,
    })));
}

pub(super) fn submit_gesture(
    worker: &DeliveryWorker,
    sequence: u64,
    kind: BindingKind,
    tap_token: u64,
    qpc: u64,
) {
    assert!(worker.try_submit_frame(Message::Observation(Observation {
        generation: 1,
        sequence,
        connection_id: 1,
        captured_qpc: qpc,
        held: HeldUpdate::Unchanged,
        wheel_edges: 0,
        gesture: Some(Gesture { kind, tap_token }),
    })));
}

pub(super) fn configuration(
    physical: &[&[Action]],
    gestures: &[(BindingKind, &[Action])],
    pointer_enabled: bool,
    scroll_enabled: bool,
    drag_enabled: bool,
) -> SessionConfiguration {
    let physical = physical
        .iter()
        .map(|actions| (*actions, false))
        .collect::<Vec<_>>();
    configuration_with_touch(
        &physical,
        gestures,
        pointer_enabled,
        scroll_enabled,
        drag_enabled,
    )
}

pub(super) fn configuration_with_touch(
    physical: &[(&[Action], bool)],
    gestures: &[(BindingKind, &[Action])],
    pointer_enabled: bool,
    scroll_enabled: bool,
    drag_enabled: bool,
) -> SessionConfiguration {
    let mut bindings = Vec::new();
    let mut actions = Vec::new();
    for (rule_actions, touch_dependent) in physical {
        append_binding(
            &mut bindings,
            &mut actions,
            BindingKind::Physical,
            *touch_dependent,
            rule_actions,
        );
    }
    for (kind, rule_actions) in gestures {
        append_binding(&mut bindings, &mut actions, *kind, false, rule_actions);
    }
    SessionConfiguration::new(
        &bindings,
        &actions,
        pointer_enabled,
        scroll_enabled,
        drag_enabled,
    )
    .unwrap_or_else(|error| panic!("invalid test catalogue: {error:?}"))
}

fn append_binding(
    bindings: &mut Vec<Binding>,
    actions: &mut Vec<Action>,
    kind: BindingKind,
    touch_dependent: bool,
    rule_actions: &[Action],
) {
    let first = u8::try_from(actions.len())
        .unwrap_or_else(|_| panic!("test action catalogue capacity exceeded"));
    let count = u8::try_from(rule_actions.len())
        .unwrap_or_else(|_| panic!("test rule action count exceeded"));
    actions.extend_from_slice(rule_actions);
    bindings.push(Binding {
        kind,
        touch_dependent,
        first,
        count,
    });
}

#[test]
fn ingress_pointer_epoch_tracks_only_current_baselined_pointer_ownership() {
    let mut state = IngressState::default();
    state.reset(4);
    let baseline = |sequence, connection_id| Message::Baseline {
        generation: 4,
        sequence,
        connection_id,
        captured_qpc: 100,
    };
    assert_eq!(state.observe(&baseline(1, 11)), Some(false));
    assert_eq!(state.observe(&baseline(2, 22)), Some(false));
    assert_eq!(
        state.observe(&Message::PointerReady {
            generation: 4,
            sequence: 3,
            connection_id: 11,
            captured_qpc: 100,
        }),
        Some(false)
    );

    // A second connection is registered, but the reducer would reject it as a competing owner.
    assert_eq!(
        state.observe(&Message::PointerReady {
            generation: 4,
            sequence: 4,
            connection_id: 22,
            captured_qpc: 100,
        }),
        Some(false)
    );
    assert_eq!(state.pointer_owner, 11);
    assert_eq!(
        state.observe(&Message::PointerLost {
            generation: 4,
            sequence: 5,
            connection_id: 22,
        }),
        Some(false)
    );

    assert_eq!(
        state.observe(&Message::PointerLost {
            generation: 4,
            sequence: 6,
            connection_id: 11,
        }),
        Some(true)
    );
    assert_eq!(
        state.observe(&Message::PointerLost {
            generation: 4,
            sequence: 6,
            connection_id: 11,
        }),
        None
    );
    assert_eq!(
        state.observe(&Message::PointerReady {
            generation: 4,
            sequence: 7,
            connection_id: 22,
            captured_qpc: 100,
        }),
        Some(false)
    );
    assert_eq!(state.pointer_owner, 11);

    assert_eq!(
        state.observe(&Message::Retire {
            generation: 4,
            sequence: 8,
            connection_id: 11,
        }),
        Some(true)
    );
    assert_eq!(
        state.observe(&Message::PointerReady {
            generation: 4,
            sequence: 9,
            connection_id: 22,
            captured_qpc: 100,
        }),
        Some(false)
    );
    assert_eq!(state.pointer_owner, 22);
    assert_eq!(
        state.observe(&Message::PointerLost {
            generation: 3,
            sequence: 10,
            connection_id: 22,
        }),
        None
    );
    assert_eq!(state.pointer_owner, 22);
}

#[test]
fn stale_unconfigured_wheel_edges_are_validated_before_being_discarded()
-> Result<(), Box<dyn std::error::Error>> {
    let power = Arc::new(PowerState::default());
    let wakes = Arc::new(WakeEvents::new()?);
    let worker = start_input_worker_with_configuration(
        configuration(&[], &[], false, false, false),
        &power,
        &wakes,
        |launch| {
            worker::run_with_native(
                launch,
                |_, _, _| crate::windows::mouse_admission::MouseCheck::Allowed,
                |_, _| Ok(()),
                |operation| {
                    Err(io::Error::other(format!(
                        "unexpected native action: {operation:?}"
                    )))
                },
                crate::windows::native::current_qpc,
            );
        },
    )?;

    worker.check(|worker| {
        let (qpc, _) = crate::windows::native::current_qpc()?;
        assert!(worker.try_submit_frame(Message::Baseline {
            generation: 1,
            sequence: 1,
            connection_id: 1,
            captured_qpc: qpc,
        }));
        submit_wheel_edges(worker, 2, 1, 1);
        assert!(matches!(
            recv_message(worker),
            Message::Error {
                reason: inputnext_delivery::wire::REASON_DELIVERY,
                ..
            }
        ));
        assert_eq!(recv_message(worker), Message::Revoke { generation: 1 });
        Ok(())
    })
}

fn wait_for_handle(handle: BorrowedHandle<'_>, timeout_ms: u32) -> u32 {
    // SAFETY: the borrowed handle remains open for the duration of the wait.
    unsafe { WaitForSingleObject(handle.as_raw_handle().cast(), timeout_ms) }
}

fn uptime_deadline() -> u64 {
    uptime_ms().saturating_add(2_000)
}

fn current_process_handle() -> io::Result<OwnedHandle> {
    // SAFETY: OpenProcess requests only query and wait rights on this test process.
    let handle = unsafe {
        OpenProcess(
            PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_SYNCHRONIZE,
            0,
            std::process::id(),
        )
    };
    if handle.is_null() {
        return Err(io::Error::last_os_error());
    }
    // SAFETY: OpenProcess returned one new owned process handle.
    Ok(unsafe { OwnedHandle::from_raw_handle(handle.cast()) })
}

fn unique_suffix() -> u64 {
    static NEXT_MUTEX_ID: AtomicU64 = AtomicU64::new(1);
    NEXT_MUTEX_ID.fetch_add(1, Ordering::Relaxed)
}

#[test]
fn concurrent_test_workers_use_distinct_mutex_suffixes() {
    use std::collections::HashSet;
    use std::sync::Barrier;

    const WORKERS: usize = 8;
    const IDS_PER_WORKER: usize = 1024;
    let start = Barrier::new(WORKERS);
    std::thread::scope(|scope| {
        let threads: [_; WORKERS] = std::array::from_fn(|_| {
            scope.spawn(|| {
                start.wait();
                std::array::from_fn::<_, IDS_PER_WORKER, _>(|_| unique_suffix())
            })
        });
        let mut seen = HashSet::new();
        for thread in threads {
            let suffixes = thread
                .join()
                .unwrap_or_else(|panic| std::panic::resume_unwind(panic));
            for suffix in suffixes {
                assert!(seen.insert(suffix), "duplicate test mutex suffix {suffix}");
            }
        }
    });
}
