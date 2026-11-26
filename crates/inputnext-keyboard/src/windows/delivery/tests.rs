use std::io;
use std::os::windows::io::{AsRawHandle, FromRawHandle, OwnedHandle};
use std::sync::Arc;
use std::sync::atomic::Ordering;
use std::sync::mpsc::{Receiver, TrySendError, sync_channel};
use std::thread;
use std::time::Duration;

use super::super::native::{WakeEvents, current_qpc};
use super::super::power::{PowerLease, PowerState};
use super::{Control, DeliveryWorker, WorkerLaunch, WorkerOutput, WorkerStart, worker};
use inputnext_keyboard::{Direction, KeyCode, Message};
use windows_sys::Win32::Foundation::{
    ERROR_ACCESS_DENIED, WAIT_ABANDONED, WAIT_OBJECT_0, WAIT_TIMEOUT,
};
use windows_sys::Win32::System::Threading::{
    CreateMutexW, OpenProcess, PROCESS_QUERY_LIMITED_INFORMATION, PROCESS_SYNCHRONIZE,
    ReleaseMutex, WaitForSingleObject,
};
use windows_sys::Win32::UI::WindowsAndMessaging::{PBT_APMRESUMEAUTOMATIC, PBT_APMSUSPEND};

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

fn worker_with_one_slot() -> io::Result<(DeliveryWorker, Receiver<Message>)> {
    let (sender, receiver) = sync_channel(1);
    let (_start_sender, start_receiver) = sync_channel(1);
    let (_output_sender, output_receiver) = sync_channel(1);
    let worker = DeliveryWorker {
        sender,
        start_receiver,
        output_receiver,
        control: Arc::new(Control::new(
            Arc::new(PowerState::default()),
            Arc::new(WakeEvents::new()?),
        )),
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

    assert!(!worker.try_submit_frame(frame(2)));
    assert_eq!(worker.control.revoke_epoch.load(Ordering::Acquire), 1);
    assert_eq!(receiver.try_recv(), Ok(frame(1)));
    assert!(worker.try_submit_frame(frame(3)));
    assert_eq!(worker.control.revoke_epoch.load(Ordering::Acquire), 1);
    assert_eq!(receiver.try_recv(), Ok(frame(3)));
    Ok(())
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

#[test]
fn a_pre_signaled_wake_event_survives_an_unrelated_rust_park() -> io::Result<()> {
    let wakes = WakeEvents::new()?;
    wakes.wake_delivery();
    thread::current().unpark();
    thread::park();
    assert_eq!(wait_for_handle(wakes.delivery(), 0), WAIT_OBJECT_0);
    assert_eq!(wait_for_handle(wakes.delivery(), 0), WAIT_TIMEOUT);
    Ok(())
}

#[test]
fn control_changes_publish_output_without_activity_frames() -> Result<(), Box<dyn std::error::Error>>
{
    let name = format!(
        "Local\\InputNext.Keyboard.test.{}.{}",
        std::process::id(),
        unique_suffix()
    );
    let power = Arc::new(PowerState::default());
    let wake = Arc::new(WakeEvents::new()?);
    let mut test_worker = TestWorker(DeliveryWorker::start(
        [None; inputnext_keyboard::SOURCE_COUNT],
        name,
        std::process::id(),
        current_process_handle()?,
        Vec::new(),
        Arc::clone(&wake),
        Arc::clone(&power),
    )?);
    let worker = &test_worker.0;
    assert_eq!(
        worker.wait_started(uptime_deadline())?,
        WorkerStart::Acquired
    );

    let now = super::uptime_ms();
    worker.observe_lease(
        PowerLease {
            deadline_ms: now.saturating_add(60_000),
            epoch: 0,
        },
        now,
    );
    worker.observe_focus(true, 0);
    wait_for_notification(worker);
    assert!(matches!(
        worker.try_recv_output(),
        Some(WorkerOutput::Message(Message::Grant { generation: 1 }))
    ));

    // The worker receives the power wake directly, without any IPC or lease update.
    assert!(power.observe_notification(PBT_APMSUSPEND));
    wake.wake_delivery();
    wait_for_notification(worker);
    assert!(matches!(
        worker.try_recv_output(),
        Some(WorkerOutput::Message(Message::Revoke { generation: 1 }))
    ));
    assert!(power.observe_notification(PBT_APMRESUMEAUTOMATIC));
    wake.wake_delivery();
    worker.observe_lease(
        PowerLease {
            deadline_ms: now.saturating_add(70_000),
            epoch: 0,
        },
        now,
    );
    assert_eq!(wait_for_handle(wake.supervisor(), 25), WAIT_TIMEOUT);
    let now = super::uptime_ms();
    worker.observe_lease(
        PowerLease {
            deadline_ms: now.saturating_add(60_000),
            epoch: 1,
        },
        now,
    );
    wait_for_notification(worker);
    assert!(matches!(
        worker.try_recv_output(),
        Some(WorkerOutput::Message(Message::Grant { generation: 2 }))
    ));
    worker.observe_focus(false, 1);
    wait_for_notification(worker);
    assert!(matches!(
        worker.try_recv_output(),
        Some(WorkerOutput::Message(Message::Revoke { generation: 2 }))
    ));

    worker.request_terminal();
    assert_eq!(wait_for_handle(worker.thread_handle(), 0), WAIT_TIMEOUT);
    worker.transport_drained();
    wait_for_notification(worker);
    assert!(matches!(
        worker.try_recv_output(),
        Some(WorkerOutput::Settled)
    ));
    assert_eq!(
        wait_for_handle(worker.thread_handle(), 2_000),
        WAIT_OBJECT_0
    );
    test_worker.0.join_after_cleanup();
    Ok(())
}

fn wait_for_notification(worker: &DeliveryWorker) {
    assert_eq!(
        wait_for_handle(worker.control.wakes.supervisor(), 2_000),
        WAIT_OBJECT_0
    );
}

fn key_worker(
    power: &Arc<PowerState>,
    wakes: &Arc<WakeEvents>,
    run: impl FnOnce(WorkerLaunch) + Send + 'static,
) -> io::Result<TestWorker> {
    let mut routes = [None; inputnext_keyboard::SOURCE_COUNT];
    let Ok(key) = KeyCode::new(0x1e) else {
        panic!("the test scan code must be valid");
    };
    routes[0] = Some(key);
    let test_worker = TestWorker(DeliveryWorker::start_with_runner(
        routes,
        format!(
            "Local\\InputNext.Keyboard.test.{}.{}",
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
        WorkerStart::Acquired
    );
    worker.observe_focus(true, 0);
    publish_test_lease(worker, 0);
    assert_eq!(recv_message(worker), Message::Grant { generation: 1 });
    Ok(test_worker)
}

fn publish_test_lease(worker: &DeliveryWorker, epoch: u64) {
    let now = super::uptime_ms();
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
        let wait = u32::try_from(deadline.saturating_sub(super::uptime_ms())).unwrap_or(0);
        assert_eq!(
            wait_for_handle(worker.control.wakes.supervisor(), wait),
            WAIT_OBJECT_0
        );
    }
}

fn submit_initial_press(worker: &DeliveryWorker) -> io::Result<()> {
    let (qpc, _) = current_qpc()?;
    assert!(worker.try_submit_frame(Message::Baseline {
        generation: 1,
        sequence: 1,
        connection_id: 1,
        captured_qpc: qpc
    }));
    assert!(worker.try_submit_frame(Message::Activity {
        generation: 1,
        sequence: 2,
        connection_id: 1,
        captured_qpc: qpc,
        active_mask: 1
    }));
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
            |_, _| probe_started.try_send(()).is_ok() && probe_resume.recv().is_ok(),
            |operation| {
                let _ = called.try_send(operation);
                Ok(())
            },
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
    let power = Arc::new(PowerState::default());
    let wakes = Arc::new(WakeEvents::new()?);
    let (called, operations) = sync_channel(1);
    let (complete, completed) = sync_channel(1);
    let worker = key_worker(&power, &wakes, move |launch| {
        worker::run_with_native(
            launch,
            |_, _| true,
            |operation| {
                match called.try_send(operation) {
                    Ok(()) => (),
                    // The test has left the scenario. Let terminal cleanup settle any debt.
                    Err(TrySendError::Disconnected(_)) => return Ok(()),
                    Err(error) => return Err(io::Error::other(error)),
                }
                completed.recv().unwrap_or(Ok(()))
            },
        );
    })?;
    worker.check(move |worker| {
        submit_initial_press(worker)?;
        let down = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(down.direction, Direction::Down);

        suspend_and_resume(&power, &wakes);
        publish_test_lease(worker, 1);
        complete.try_send(Ok(()))?;
        assert_eq!(recv_message(worker), Message::Revoke { generation: 1 });
        let up = operations.recv_timeout(WORKER_TEST_TIMEOUT)?;
        assert_eq!(up.direction, Direction::Up);
        assert_eq!(up.key, down.key);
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
        assert_eq!(retry.key, down.key);
        assert!(worker.try_recv_output().is_none());
        complete.try_send(Ok(()))?;
        assert_eq!(recv_message(worker), Message::Grant { generation: 2 });
        Ok(())
    })
}

fn wait_for_handle(handle: std::os::windows::io::BorrowedHandle<'_>, timeout_ms: u32) -> u32 {
    // SAFETY: the borrowed handle remains open for the duration of the wait.
    unsafe { WaitForSingleObject(handle.as_raw_handle().cast(), timeout_ms) }
}

#[test]
fn abandoned_mutex_is_reported_without_starting_delivery() -> Result<(), Box<dyn std::error::Error>>
{
    let name = format!(
        "Local\\InputNext.Keyboard.test.{}.{}",
        std::process::id(),
        unique_suffix()
    );
    let wide: Vec<u16> = name.encode_utf16().chain(std::iter::once(0)).collect();
    let (sender, receiver) = sync_channel(1);
    let owner_name = wide;
    let owner = thread::spawn(move || {
        // SAFETY: the unique test name creates an isolated mutex for this test.
        let handle = unsafe { CreateMutexW(std::ptr::null(), 0, owner_name.as_ptr()) };
        assert!(!handle.is_null());
        // SAFETY: this thread waits on the mutex handle it created.
        assert_eq!(unsafe { WaitForSingleObject(handle, 0) }, WAIT_OBJECT_0);
        // SAFETY: transfer the still-open handle to the test thread; thread exit abandons ownership.
        assert!(
            sender
                .send(unsafe { OwnedHandle::from_raw_handle(handle.cast()) })
                .is_ok()
        );
    });
    assert!(owner.join().is_ok());
    let held_handle = receiver.recv()?;
    let routes = [None; inputnext_keyboard::SOURCE_COUNT];
    let worker = DeliveryWorker::start(
        routes,
        name,
        std::process::id(),
        current_process_handle()?,
        Vec::new(),
        Arc::new(WakeEvents::new()?),
        Arc::new(PowerState::default()),
    )?;
    assert_eq!(
        worker.wait_started(uptime_deadline())?,
        WorkerStart::Abandoned
    );
    assert!(worker.try_recv_output().is_none());
    // The rejecting worker must leave the mutex abandoned, rather than pretending its ledger
    // was recovered by releasing ownership normally.
    // SAFETY: the retained fixture handle keeps the mutex object alive for this observation.
    assert_eq!(
        unsafe { WaitForSingleObject(held_handle.as_raw_handle().cast(), 2_000) },
        WAIT_ABANDONED
    );
    // SAFETY: WAIT_ABANDONED transfers ownership to this observing test thread.
    assert_ne!(
        unsafe { ReleaseMutex(held_handle.as_raw_handle().cast()) },
        0
    );
    drop(held_handle);
    Ok(())
}

#[test]
fn occupied_mutex_is_rejected_without_waiting_for_cleanup() -> Result<(), Box<dyn std::error::Error>>
{
    let name = format!(
        "Local\\InputNext.Keyboard.test.{}.{}",
        std::process::id(),
        unique_suffix()
    );
    let wide: Vec<u16> = name.encode_utf16().chain(std::iter::once(0)).collect();
    // SAFETY: the unique test name creates an isolated mutex for this test.
    let mutex = unsafe { CreateMutexW(std::ptr::null(), 0, wide.as_ptr()) };
    assert!(!mutex.is_null());
    // SAFETY: the test thread owns the named mutex it just created.
    assert_eq!(unsafe { WaitForSingleObject(mutex, 0) }, WAIT_OBJECT_0);
    let worker = DeliveryWorker::start(
        [None; inputnext_keyboard::SOURCE_COUNT],
        name,
        std::process::id(),
        current_process_handle()?,
        Vec::new(),
        Arc::new(WakeEvents::new()?),
        Arc::new(PowerState::default()),
    )?;
    assert_eq!(worker.wait_started(uptime_deadline())?, WorkerStart::Busy);
    // SAFETY: this test thread acquired the mutex and releases it on the same thread.
    assert_ne!(unsafe { ReleaseMutex(mutex) }, 0);
    // SAFETY: the handle was created by this test thread and is now closed by drop.
    drop(unsafe { OwnedHandle::from_raw_handle(mutex.cast()) });
    Ok(())
}

fn uptime_deadline() -> u64 {
    super::uptime_ms().saturating_add(2_000)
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

fn unique_suffix() -> String {
    use std::time::{SystemTime, UNIX_EPOCH};
    SystemTime::now().duration_since(UNIX_EPOCH).map_or_else(
        |_| "fallback".to_owned(),
        |elapsed| elapsed.as_nanos().to_string(),
    )
}
