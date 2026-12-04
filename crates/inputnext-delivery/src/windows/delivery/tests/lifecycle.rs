use std::io;
use std::os::windows::io::{AsRawHandle, FromRawHandle, OwnedHandle};
use std::sync::Arc;
use std::sync::mpsc::sync_channel;
use std::thread;

use super::super::{DeliveryWorker, WorkerOutput, WorkerStartError};
use super::{
    TestWorker, configuration, current_process_handle, unique_suffix, uptime_deadline,
    wait_for_handle,
};
use crate::windows::native::WakeEvents;
use crate::windows::power::{PowerLease, PowerState};
use inputnext_delivery::Message;
use windows_sys::Win32::Foundation::{WAIT_ABANDONED, WAIT_OBJECT_0, WAIT_TIMEOUT};
use windows_sys::Win32::System::Threading::{CreateMutexW, ReleaseMutex, WaitForSingleObject};
use windows_sys::Win32::UI::WindowsAndMessaging::{PBT_APMRESUMEAUTOMATIC, PBT_APMSUSPEND};

fn wait_for_notification(worker: &DeliveryWorker) {
    assert_eq!(
        wait_for_handle(worker.control.wakes.supervisor(), 2_000),
        WAIT_OBJECT_0
    );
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
fn control_changes_publish_output_without_observations() -> Result<(), Box<dyn std::error::Error>> {
    let name = format!(
        "Local\\InputNext.Delivery.test.{}.{}",
        std::process::id(),
        unique_suffix()
    );
    let power = Arc::new(PowerState::default());
    let wake = Arc::new(WakeEvents::new()?);
    let mut test_worker = TestWorker(DeliveryWorker::start_with_configuration(
        configuration(&[], &[], false, false, false),
        name,
        std::process::id(),
        current_process_handle()?,
        Vec::new(),
        Arc::clone(&wake),
        Arc::clone(&power),
    )?);
    let worker = &test_worker.0;
    assert!(worker.wait_started(uptime_deadline())?.is_ok());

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

#[test]
fn abandoned_mutex_is_reported_without_starting_delivery() -> Result<(), Box<dyn std::error::Error>>
{
    let name = format!(
        "Local\\InputNext.Delivery.test.{}.{}",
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
    let worker = DeliveryWorker::start_with_configuration(
        configuration(&[], &[], false, false, false),
        name,
        std::process::id(),
        current_process_handle()?,
        Vec::new(),
        Arc::new(WakeEvents::new()?),
        Arc::new(PowerState::default()),
    )?;
    assert_eq!(
        worker.wait_started(uptime_deadline())?,
        Err(WorkerStartError::Abandoned)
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
        "Local\\InputNext.Delivery.test.{}.{}",
        std::process::id(),
        unique_suffix()
    );
    let wide: Vec<u16> = name.encode_utf16().chain(std::iter::once(0)).collect();
    // SAFETY: the unique test name creates an isolated mutex for this test.
    let mutex = unsafe { CreateMutexW(std::ptr::null(), 0, wide.as_ptr()) };
    assert!(!mutex.is_null());
    // SAFETY: the test thread owns the named mutex it just created.
    assert_eq!(unsafe { WaitForSingleObject(mutex, 0) }, WAIT_OBJECT_0);
    let worker = DeliveryWorker::start_with_configuration(
        configuration(&[], &[], false, false, false),
        name,
        std::process::id(),
        current_process_handle()?,
        Vec::new(),
        Arc::new(WakeEvents::new()?),
        Arc::new(PowerState::default()),
    )?;
    assert_eq!(
        worker.wait_started(uptime_deadline())?,
        Err(WorkerStartError::Busy)
    );
    // SAFETY: this test thread acquired the mutex and releases it on the same thread.
    assert_ne!(unsafe { ReleaseMutex(mutex) }, 0);
    // SAFETY: the handle was created by this test thread and is now closed by drop.
    drop(unsafe { OwnedHandle::from_raw_handle(mutex.cast()) });
    Ok(())
}
