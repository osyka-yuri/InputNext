mod worker;

use std::cell::RefCell;
use std::io;
use std::os::windows::io::{AsHandle, BorrowedHandle, OwnedHandle};
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, AtomicU64, AtomicUsize, Ordering};
use std::sync::mpsc::{Receiver, RecvTimeoutError, SyncSender, sync_channel};
use std::thread::{self, JoinHandle};
use std::time::Duration;

use super::native::{WakeEvents, uptime_ms};
use super::power::{PowerLease, PowerState};
use inputnext_delivery::{DragPhase, HeldUpdate, Message, SessionConfiguration};

const DELIVERY_QUEUE_CAPACITY: usize = 256;
const OUTBOUND_CAPACITY: usize = 32;
const POINTER_MOTION_QUEUE_CAPACITY: usize = 4;
const MAX_INGRESS_CONNECTIONS: usize = inputnext_delivery::delivery::MAX_CONNECTIONS;

fn is_motion(message: &Message) -> bool {
    matches!(message, Message::Move { .. } | Message::Scroll { .. })
}

fn pointer_epoch_sensitive(message: &Message) -> bool {
    match message {
        Message::Move { .. }
        | Message::Scroll { .. }
        | Message::Drag {
            phase: DragPhase::Begin,
            ..
        } => true,
        Message::Observation(observation) => observation.gesture.is_some(),
        _ => false,
    }
}

fn is_optional_observation(message: &Message) -> bool {
    matches!(message, Message::Observation(observation) if observation.held == HeldUpdate::Unchanged)
}

#[derive(Debug, Eq, PartialEq)]
pub(super) enum WorkerStartError {
    Busy,
    Abandoned,
    Failed,
}

type WorkerStart = Result<SessionConfiguration, WorkerStartError>;

#[derive(Debug)]
#[allow(
    clippy::large_enum_variant,
    reason = "The fixed-capacity message queue avoids per-event heap allocation."
)]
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
    queued_motion: AtomicUsize,
    pointer_epoch: AtomicU64,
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
            queued_motion: AtomicUsize::new(0),
            pointer_epoch: AtomicU64::new(0),
            power,
            wakes,
        }
    }

    fn message_dequeued(&self, message: &Message) {
        if is_motion(message) {
            let _ = self
                .queued_motion
                .try_update(Ordering::AcqRel, Ordering::Acquire, |queued| {
                    queued.checked_sub(1)
                });
        }
    }

    fn pointer_epoch_is_current(&self, epoch: u64) -> bool {
        self.pointer_epoch.load(Ordering::Acquire) == epoch
    }
}

#[derive(Clone, Copy, Debug, Default)]
struct IngressState {
    generation: u64,
    sequence: u64,
    connections: [u64; MAX_INGRESS_CONNECTIONS],
    pointer_owner: u64,
}

impl IngressState {
    fn reset(&mut self, generation: u64) {
        *self = Self {
            generation,
            ..Self::default()
        };
    }

    fn observe(&mut self, message: &Message) -> Option<bool> {
        let Some((generation, sequence)) = message_generation_sequence(message) else {
            return Some(false);
        };
        if generation != self.generation || sequence == 0 || sequence <= self.sequence {
            return None;
        }
        self.sequence = sequence;

        match *message {
            Message::Baseline { connection_id, .. } => {
                self.register_connection(connection_id);
                Some(false)
            }
            Message::PointerReady { connection_id, .. }
                if self.has_connection(connection_id)
                    && (self.pointer_owner == 0 || self.pointer_owner == connection_id) =>
            {
                self.pointer_owner = connection_id;
                Some(false)
            }
            Message::PointerLost { connection_id, .. }
            | Message::Drag {
                connection_id,
                phase: DragPhase::Cancel,
                ..
            } if self.pointer_owner == connection_id => Some(true),
            Message::Retire { connection_id, .. } if self.has_connection(connection_id) => {
                let invalidates_pointer = self.pointer_owner == connection_id;
                self.unregister_connection(connection_id);
                if invalidates_pointer {
                    self.pointer_owner = 0;
                }
                Some(invalidates_pointer)
            }
            _ => Some(false),
        }
    }

    fn has_connection(&self, connection_id: u64) -> bool {
        connection_id != 0 && self.connections.contains(&connection_id)
    }

    fn register_connection(&mut self, connection_id: u64) {
        if connection_id == 0 || self.has_connection(connection_id) {
            return;
        }
        if let Some(empty) = self.connections.iter_mut().find(|id| **id == 0) {
            *empty = connection_id;
        }
    }

    fn unregister_connection(&mut self, connection_id: u64) {
        if let Some(slot) = self.connections.iter_mut().find(|id| **id == connection_id) {
            *slot = 0;
        }
    }
}

#[derive(Debug)]
struct QueuedFrame {
    message: Message,
    pointer_epoch: u64,
}

#[derive(Debug)]
struct WorkerLaunch {
    configuration: SessionConfiguration,
    mutex_name: String,
    parent_pid: u32,
    parent_handle: OwnedHandle,
    desktop_name: Vec<u16>,
    receiver: Receiver<QueuedFrame>,
    start_sender: SyncSender<WorkerStart>,
    notifications: WorkerNotifications,
    control: Arc<Control>,
}

#[derive(Debug)]
pub(super) struct DeliveryWorker {
    sender: SyncSender<QueuedFrame>,
    start_receiver: Receiver<WorkerStart>,
    output_receiver: Receiver<WorkerOutput>,
    control: Arc<Control>,
    ingress: RefCell<IngressState>,
    thread: Option<JoinHandle<()>>,
}

impl DeliveryWorker {
    #[allow(
        clippy::too_many_arguments,
        reason = "The worker consumes independent process, desktop, wake, and power handles."
    )]
    #[allow(
        clippy::large_types_passed_by_value,
        reason = "The immutable fixed-size session catalogue is transferred once into the worker."
    )]
    pub(super) fn start_with_configuration(
        configuration: SessionConfiguration,
        mutex_name: String,
        parent_pid: u32,
        parent_handle: OwnedHandle,
        desktop_name: Vec<u16>,
        wakes: Arc<WakeEvents>,
        power: Arc<PowerState>,
    ) -> io::Result<Self> {
        Self::start_with_configuration_and_runner(
            configuration,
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
        reason = "The worker consumes independent process, desktop, wake, and power handles."
    )]
    #[allow(
        clippy::large_types_passed_by_value,
        reason = "The immutable fixed-size session catalogue is transferred once into the worker."
    )]
    fn start_with_configuration_and_runner(
        configuration: SessionConfiguration,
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
            .name("inputnext-delivery-worker".to_owned())
            .spawn(move || {
                run(WorkerLaunch {
                    configuration,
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
            ingress: RefCell::new(IngressState::default()),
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
        let is_motion = is_motion(&message);
        let optional_observation = is_optional_observation(&message);
        let is_drag_begin = matches!(
            message,
            Message::Drag {
                phase: DragPhase::Begin,
                ..
            }
        );
        let is_disposable = is_motion || optional_observation || is_drag_begin;
        let Some(invalidates_pointer) = self.ingress.borrow_mut().observe(&message) else {
            return true;
        };
        if invalidates_pointer {
            // Retire queued contact effects as soon as loss or cancellation is known.
            self.control.pointer_epoch.fetch_add(1, Ordering::AcqRel);
        }
        if is_motion
            && self
                .control
                .queued_motion
                .try_update(Ordering::AcqRel, Ordering::Acquire, |queued| {
                    (queued < POINTER_MOTION_QUEUE_CAPACITY).then_some(queued + 1)
                })
                .is_err()
        {
            // Motion is expendable. Saturation must not revoke discrete input delivery.
            return true;
        }
        let pointer_epoch = if pointer_epoch_sensitive(&message) {
            self.control.pointer_epoch.load(Ordering::Acquire)
        } else {
            0
        };
        let sent = self
            .sender
            .try_send(QueuedFrame {
                message,
                pointer_epoch,
            })
            .is_ok();
        if !sent {
            if is_motion {
                self.control.queued_motion.fetch_sub(1, Ordering::AcqRel);
            }
            if is_disposable {
                // Motion and one-shot gestures are expendable. Saturation must not revoke held input.
                return true;
            }
            bump_revoke_epoch(&self.control);
            self.wake();
        }
        if sent {
            self.wake();
        }
        sent
    }

    pub(super) fn try_recv_output(&self) -> Option<WorkerOutput> {
        let output = self.output_receiver.try_recv().ok()?;
        if let WorkerOutput::Message(message) = &output {
            let mut ingress = self.ingress.borrow_mut();
            match *message {
                Message::Grant { generation } => ingress.reset(generation),
                Message::Revoke { generation } if ingress.generation == generation => {
                    ingress.reset(0);
                }
                _ => {}
            }
        }
        Some(output)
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

pub(super) fn message_generation_sequence(message: &Message) -> Option<(u64, u64)> {
    match *message {
        Message::Baseline {
            generation,
            sequence,
            ..
        }
        | Message::Observation(inputnext_delivery::Observation {
            generation,
            sequence,
            ..
        })
        | Message::Retire {
            generation,
            sequence,
            ..
        }
        | Message::PointerReady {
            generation,
            sequence,
            ..
        }
        | Message::PointerLost {
            generation,
            sequence,
            ..
        }
        | Message::Move {
            generation,
            sequence,
            ..
        }
        | Message::Scroll {
            generation,
            sequence,
            ..
        }
        | Message::Drag {
            generation,
            sequence,
            ..
        } => Some((generation, sequence)),
        _ => None,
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
pub(super) mod tests;
