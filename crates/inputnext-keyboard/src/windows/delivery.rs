mod worker;

use std::io;
use std::os::windows::io::{AsHandle, BorrowedHandle, OwnedHandle};
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::mpsc::{Receiver, RecvTimeoutError, SyncSender, sync_channel};
use std::thread::{self, JoinHandle};
use std::time::Duration;

use super::native::{WakeEvents, uptime_ms};
use super::power::{PowerLease, PowerState};
use inputnext_keyboard::{KeyCode, Message, SOURCE_COUNT};

const DELIVERY_QUEUE_CAPACITY: usize = 256;
const OUTBOUND_CAPACITY: usize = 32;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub(super) enum WorkerStart {
    Acquired,
    Busy,
    Abandoned,
    Failed,
}

#[derive(Debug)]
pub(super) enum WorkerOutput {
    Message(Message),
    Settled,
}

#[derive(Debug)]
struct WorkerNotifications {
    sender: SyncSender<WorkerOutput>,
    wakes: Arc<WakeEvents>,
}

impl WorkerNotifications {
    fn publish(&self, output: WorkerOutput) -> bool {
        let sent = self.sender.try_send(output).is_ok();
        self.notify();
        sent
    }

    fn notify(&self) {
        self.wakes.wake_supervisor();
    }
}

#[derive(Debug)]
struct Control {
    eligible: AtomicBool,
    lease_until_ms: AtomicU64,
    lease_epoch: AtomicU64,
    terminal: AtomicBool,
    transport_drained: AtomicBool,
    failed: AtomicBool,
    focus_epoch: AtomicU64,
    revoke_epoch: AtomicU64,
    reset_generation: AtomicU64,
    power: Arc<PowerState>,
    wakes: Arc<WakeEvents>,
}

impl Control {
    fn new(power: Arc<PowerState>, wakes: Arc<WakeEvents>) -> Self {
        Self {
            eligible: AtomicBool::new(false),
            lease_until_ms: AtomicU64::new(0),
            lease_epoch: AtomicU64::new(0),
            terminal: AtomicBool::new(false),
            transport_drained: AtomicBool::new(false),
            failed: AtomicBool::new(false),
            focus_epoch: AtomicU64::new(0),
            revoke_epoch: AtomicU64::new(0),
            reset_generation: AtomicU64::new(0),
            power,
            wakes,
        }
    }
}

#[derive(Debug)]
struct WorkerLaunch {
    routes: [Option<KeyCode>; SOURCE_COUNT],
    mutex_name: String,
    parent_pid: u32,
    parent_handle: OwnedHandle,
    desktop_name: Vec<u16>,
    receiver: Receiver<Message>,
    start_sender: SyncSender<WorkerStart>,
    notifications: WorkerNotifications,
    control: Arc<Control>,
}

#[derive(Debug)]
pub(super) struct DeliveryWorker {
    sender: SyncSender<Message>,
    start_receiver: Receiver<WorkerStart>,
    output_receiver: Receiver<WorkerOutput>,
    control: Arc<Control>,
    thread: Option<JoinHandle<()>>,
}

impl DeliveryWorker {
    pub(super) fn start(
        routes: [Option<KeyCode>; SOURCE_COUNT],
        mutex_name: String,
        parent_pid: u32,
        parent_handle: OwnedHandle,
        desktop_name: Vec<u16>,
        wakes: Arc<WakeEvents>,
        power: Arc<PowerState>,
    ) -> io::Result<Self> {
        Self::start_with_runner(
            routes,
            mutex_name,
            parent_pid,
            parent_handle,
            desktop_name,
            wakes,
            power,
            worker::run,
        )
    }

    #[allow(
        clippy::too_many_arguments,
        reason = "Tests replace only the native runner; the worker launch remains identical."
    )]
    fn start_with_runner(
        routes: [Option<KeyCode>; SOURCE_COUNT],
        mutex_name: String,
        parent_pid: u32,
        parent_handle: OwnedHandle,
        desktop_name: Vec<u16>,
        wakes: Arc<WakeEvents>,
        power: Arc<PowerState>,
        run: impl FnOnce(WorkerLaunch) + Send + 'static,
    ) -> io::Result<Self> {
        let (sender, receiver) = sync_channel(DELIVERY_QUEUE_CAPACITY);
        let (start_sender, start_receiver) = sync_channel(1);
        let (output_sender, output_receiver) = sync_channel(OUTBOUND_CAPACITY);
        let notifications = WorkerNotifications {
            sender: output_sender,
            wakes: Arc::clone(&wakes),
        };
        let control = Arc::new(Control::new(power, wakes));
        let thread_control = Arc::clone(&control);
        let worker = thread::Builder::new()
            .name("inputnext-keyboard-delivery".to_owned())
            .spawn(move || {
                run(WorkerLaunch {
                    routes,
                    mutex_name,
                    parent_pid,
                    parent_handle,
                    desktop_name,
                    receiver,
                    start_sender,
                    notifications,
                    control: thread_control,
                });
            })?;
        Ok(Self {
            sender,
            start_receiver,
            output_receiver,
            control,
            thread: Some(worker),
        })
    }

    pub(super) fn wait_started(&self, deadline_ms: u64) -> io::Result<WorkerStart> {
        let remaining = deadline_ms.saturating_sub(uptime_ms());
        self.start_receiver
            .recv_timeout(Duration::from_millis(remaining))
            .map_err(|error| match error {
                RecvTimeoutError::Timeout => io::Error::new(
                    io::ErrorKind::TimedOut,
                    "delivery worker initialization timed out",
                ),
                RecvTimeoutError::Disconnected => io::Error::new(
                    io::ErrorKind::BrokenPipe,
                    "delivery worker exited before initialization completed",
                ),
            })
    }

    pub(super) fn observe_focus(&self, eligible: bool, epoch: u64) {
        let previous_epoch = self.control.focus_epoch.swap(epoch, Ordering::AcqRel);
        let previous_eligibility = self.control.eligible.swap(eligible, Ordering::AcqRel);
        if previous_epoch != epoch || previous_eligibility && !eligible {
            bump_revoke_epoch(&self.control);
        }
        if previous_epoch != epoch || previous_eligibility != eligible {
            self.wake();
        }
    }

    pub(super) fn observe_lease(&self, lease: PowerLease, observed_at_ms: u64) {
        let current_power = self.control.power.snapshot();
        if lease.epoch != current_power.epoch || current_power.suspended && lease.deadline_ms != 0 {
            return;
        }

        let previous = self.control.lease_until_ms.load(Ordering::Acquire);
        let previous_epoch = self.control.lease_epoch.load(Ordering::Acquire);
        let epoch_changed = previous_epoch != lease.epoch;
        let lease_lapsed = previous != 0
            && (lease.deadline_ms == 0 || observed_at_ms >= previous || epoch_changed);
        if lease_lapsed || epoch_changed {
            // Readers acquire epoch before deadline. Clearing first prevents a fresh epoch
            // from borrowing an old deadline. Only the supervisor publishes leases.
            self.control.lease_until_ms.store(0, Ordering::Release);
        }
        if lease_lapsed {
            bump_revoke_epoch(&self.control);
        }
        if epoch_changed {
            self.control
                .lease_epoch
                .store(lease.epoch, Ordering::Release);
        }
        self.control
            .lease_until_ms
            .store(lease.deadline_ms, Ordering::Release);
        if previous != lease.deadline_ms
            || previous_epoch != lease.epoch
            || (previous != 0 && observed_at_ms >= previous)
        {
            self.wake();
        }
    }

    pub(super) fn try_submit_frame(&self, message: Message) -> bool {
        let sent = self.sender.try_send(message).is_ok();
        if !sent {
            bump_revoke_epoch(&self.control);
        }
        self.wake();
        sent
    }

    pub(super) fn try_recv_output(&self) -> Option<WorkerOutput> {
        self.output_receiver.try_recv().ok()
    }

    pub(super) fn thread_handle(&self) -> BorrowedHandle<'_> {
        let Some(thread) = &self.thread else {
            panic!("delivery thread handle is available before join");
        };
        thread.as_handle()
    }

    pub(super) fn request_reset_generation(&self, generation: u64) {
        self.control
            .reset_generation
            .fetch_max(generation, Ordering::AcqRel);
        self.wake();
    }

    pub(super) fn request_terminal(&self) {
        self.control.terminal.store(true, Ordering::Release);
        bump_revoke_epoch(&self.control);
        self.wake();
    }

    pub(super) fn transport_drained(&self) {
        self.control
            .transport_drained
            .store(true, Ordering::Release);
        self.wake();
    }

    pub(super) fn failed(&self) -> bool {
        self.control.failed.load(Ordering::Acquire)
    }

    pub(super) fn is_finished(&self) -> bool {
        self.thread.as_ref().is_none_or(JoinHandle::is_finished)
    }

    pub(super) fn join_after_cleanup(&mut self) {
        if let Some(worker) = self.thread.take() {
            let _ = worker.join();
        }
    }

    fn wake(&self) {
        self.control.wakes.wake_delivery();
    }
}

fn bump_revoke_epoch(control: &Control) {
    if control
        .revoke_epoch
        .try_update(Ordering::AcqRel, Ordering::Acquire, |value| {
            value.checked_add(1)
        })
        .is_err()
    {
        control.failed.store(true, Ordering::Release);
        control.terminal.store(true, Ordering::Release);
    }
}

#[cfg(test)]
#[allow(
    unsafe_code,
    reason = "The tests create and observe real Win32 mutexes and events."
)]
mod tests;
