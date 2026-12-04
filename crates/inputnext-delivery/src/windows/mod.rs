//! Native Windows process, transport, focus, and delivery coordination.

mod bootstrap;
mod delivery;
mod focus;
mod heartbeat;
mod mouse_admission;
mod native;
mod pipe;
mod power;

use std::ffi::OsString;
use std::io;
use std::os::windows::io::AsRawHandle;
use std::sync::Arc;

use bootstrap::{Arguments, BootstrapError, ParentProcess};
use delivery::{DeliveryWorker, WorkerOutput, WorkerStartError};
use focus::FocusObserver;
use heartbeat::Heartbeat;
use inputnext_delivery::wire::{
    Message, REASON_ABANDONED_MUTEX, REASON_BOOTSTRAP, REASON_BUSY, REASON_DELIVERY,
    REASON_PROTOCOL, decode_frame, decode_handshake,
};
use inputnext_delivery::{Handshake, HandshakeKind, SessionConfiguration};
use native::{WakeEvents, uptime_ms, wait_for_messages_and_handles};
use pipe::OverlappedPipe;
use power::{PowerLease, PowerMonitor};
use windows_sys::Win32::Foundation::WAIT_FAILED;

const INITIALIZATION_BUDGET_MS: u64 = 2_000;

#[derive(Debug)]
pub(super) enum RunError {
    Bootstrap(String),
    Io(io::Error),
    Protocol(&'static str),
    Worker(&'static str),
}

impl std::fmt::Display for RunError {
    fn fmt(&self, formatter: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::Bootstrap(error) => write!(formatter, "bootstrap failed: {error}"),
            Self::Io(error) => write!(formatter, "Windows operation failed: {error}"),
            Self::Protocol(error) => write!(formatter, "protocol failed: {error}"),
            Self::Worker(error) => write!(formatter, "delivery worker failed: {error}"),
        }
    }
}

impl From<io::Error> for RunError {
    fn from(error: io::Error) -> Self {
        Self::Io(error)
    }
}

impl From<BootstrapError> for RunError {
    fn from(error: BootstrapError) -> Self {
        Self::Bootstrap(error.to_string())
    }
}

pub(super) fn run(arguments: &[OsString]) -> Result<(), RunError> {
    let deadline = uptime_ms().saturating_add(INITIALIZATION_BUDGET_MS);
    let arguments =
        Arguments::parse(arguments).map_err(|error| RunError::Bootstrap(error.to_string()))?;
    let (mut pipe, parent) = bootstrap::connect_and_verify(&arguments, deadline)?;

    let hello = pipe.read_frame_until(deadline, Some(parent.raw()))?;
    let handshake =
        decode_handshake(&hello).map_err(|_| RunError::Protocol("invalid hello frame"))?;
    if handshake.kind != HandshakeKind::Hello {
        return Err(RunError::Protocol("expected hello"));
    }
    let Handshake {
        nonce,
        configuration,
        ..
    } = handshake;
    if nonce != arguments.nonce {
        send_initial_error(&mut pipe, &parent, deadline, REASON_PROTOCOL, 0);
        return Err(RunError::Protocol("hello nonce mismatch"));
    }

    let (
        DeliverySession {
            wakes,
            mut power,
            mut focus,
            mut worker,
        },
        installed_configuration,
    ) = initialize_delivery(&mut pipe, &parent, deadline, configuration)?;

    let ready_result = if let Some(native_error) = wakes.failure_code() {
        send_initial_error(&mut pipe, &parent, deadline, REASON_BOOTSTRAP, native_error);
        Err(io::Error::from_raw_os_error(native_error.cast_signed()))
    } else {
        pipe.queue_handshake(&Handshake {
            kind: HandshakeKind::Ready,
            nonce,
            configuration: installed_configuration,
        })
        .and_then(|()| pipe.flush_until(deadline, Some(parent.raw())))
    };
    let result = match ready_result {
        Ok(()) => supervise_active(&mut pipe, &parent, &mut focus, &worker, &power, &wakes),
        Err(error) => Err(RunError::Io(error)),
    };

    cleanup_worker(&mut pipe, &parent, &mut focus, &mut worker);
    match (result, power.unregister()) {
        (Err(error), _) => Err(error),
        (Ok(()), Err(error)) => Err(RunError::Io(error)),
        (Ok(()), Ok(())) => Ok(()),
    }
}

struct DeliverySession {
    wakes: Arc<WakeEvents>,
    power: PowerMonitor,
    focus: FocusObserver,
    worker: DeliveryWorker,
}

#[allow(
    clippy::large_types_passed_by_value,
    reason = "The immutable fixed-size session catalogue is passed once into worker startup."
)]
fn initialize_delivery(
    pipe: &mut OverlappedPipe,
    parent: &ParentProcess,
    deadline: u64,
    configuration: SessionConfiguration,
) -> Result<(DeliverySession, SessionConfiguration), RunError> {
    let expected_configuration = configuration.clone();
    let wake_and_power = WakeEvents::new().map(Arc::new).and_then(|wakes| {
        let power = PowerMonitor::register(Arc::clone(&wakes))?;
        Ok((wakes, power))
    });
    let (wakes, mut power) = match wake_and_power {
        Ok(resources) => resources,
        Err(error) => {
            send_initial_error(
                pipe,
                parent,
                deadline,
                REASON_BOOTSTRAP,
                error.raw_os_error().unwrap_or_default().cast_unsigned(),
            );
            return Err(RunError::Io(error));
        }
    };
    let mut focus = FocusObserver::install(parent.process_id(), parent.desktop_name())?;
    let mut worker = DeliveryWorker::start_with_configuration(
        configuration,
        bootstrap::mutex_name(parent)?,
        parent.process_id(),
        parent.duplicate_handle()?,
        parent.desktop_name().to_vec(),
        Arc::clone(&wakes),
        power.state(),
    )?;
    let start = match worker.wait_started(deadline) {
        Ok(start) => start,
        Err(error) if error.kind() == io::ErrorKind::BrokenPipe => {
            pipe.cancel_and_drain();
            worker.join_after_cleanup();
            return Err(RunError::Io(error));
        }
        Err(error) => {
            cleanup_worker(pipe, parent, &mut focus, &mut worker);
            return Err(RunError::Io(error));
        }
    };
    match start {
        Ok(installed_configuration) => {
            if installed_configuration != expected_configuration {
                send_initial_error(pipe, parent, deadline, REASON_PROTOCOL, 0);
                cleanup_worker(pipe, parent, &mut focus, &mut worker);
                let _ = power.unregister();
                return Err(RunError::Protocol(
                    "installed configuration does not match hello",
                ));
            }
            Ok((
                DeliverySession {
                    wakes,
                    power,
                    focus,
                    worker,
                },
                installed_configuration,
            ))
        }
        Err(WorkerStartError::Busy) => {
            send_initial_error(pipe, parent, deadline, REASON_BUSY, 0);
            pipe.cancel_and_drain();
            worker.join_after_cleanup();
            Err(RunError::Bootstrap(BootstrapError::Busy.to_string()))
        }
        Err(WorkerStartError::Abandoned) => {
            send_initial_error(pipe, parent, deadline, REASON_ABANDONED_MUTEX, 0);
            pipe.cancel_and_drain();
            worker.join_after_cleanup();
            Err(RunError::Bootstrap(BootstrapError::Abandoned.to_string()))
        }
        Err(WorkerStartError::Failed) => {
            send_initial_error(pipe, parent, deadline, REASON_BOOTSTRAP, 0);
            pipe.cancel_and_drain();
            worker.join_after_cleanup();
            Err(RunError::Worker("delivery mutex initialization failed"))
        }
    }
}

fn cleanup_worker(
    pipe: &mut OverlappedPipe,
    parent: &ParentProcess,
    focus: &mut FocusObserver,
    worker: &mut DeliveryWorker,
) {
    // Revoke before draining IPC so the worker can account for a late successful key-down.
    worker.request_terminal();
    pipe.cancel_and_drain();
    worker.transport_drained();
    while !worker.is_finished() {
        let handle = worker.thread_handle();
        let result = wait_for_messages_and_handles(&[handle.as_raw_handle()], u32::MAX);
        if result == WAIT_FAILED {
            break;
        }
        let _ = focus.pump_and_refresh(parent.process_id());
    }
    worker.join_after_cleanup();
}

#[allow(
    clippy::too_many_lines,
    reason = "The single bounded loop keeps protocol checks and delivery ordering together."
)]
fn supervise_active(
    pipe: &mut OverlappedPipe,
    parent: &ParentProcess,
    focus: &mut FocusObserver,
    worker: &DeliveryWorker,
    power: &PowerMonitor,
    wakes: &WakeEvents,
) -> Result<(), RunError> {
    let mut heartbeat = Heartbeat::new(uptime_ms(), power.snapshot());

    loop {
        if pipe.has_failure() {
            return finish_failed_transport(pipe);
        }
        focus.pump_and_refresh(parent.process_id())?;
        let focus_epoch = focus.epoch();
        let eligible = focus.is_eligible(parent.process_id(), parent.desktop_name())?;
        worker.observe_focus(eligible, focus_epoch);

        if !parent.is_alive()? {
            return Err(RunError::Io(io::Error::new(
                io::ErrorKind::BrokenPipe,
                "parent process exited",
            )));
        }
        let now = uptime_ms();
        if let Some(code) = wakes.failure_code() {
            return Err(RunError::Io(io::Error::from_raw_os_error(
                code.cast_signed(),
            )));
        }
        let power_snapshot = power.snapshot();
        if heartbeat.observe_power(power_snapshot, now) {
            worker.observe_lease(PowerLease::none(power_snapshot.epoch), now);
        }
        if let Some(lease) = heartbeat.expire(now) {
            worker.observe_lease(lease, now);
        }
        if let Some(frame) = pipe.take_frame() {
            let message =
                decode_frame(frame).map_err(|_| RunError::Protocol("invalid peer frame"))?;
            match message {
                Message::Pong { challenge } => {
                    let received_at = uptime_ms();
                    if let Some(lease) =
                        heartbeat.accept_pong(challenge, received_at, power.snapshot())
                    {
                        worker.observe_lease(lease, received_at);
                    }
                }
                Message::Baseline { .. }
                | Message::Observation(_)
                | Message::Retire { .. }
                | Message::PointerReady { .. }
                | Message::PointerLost { .. }
                | Message::Move { .. }
                | Message::Scroll { .. }
                | Message::Drag { .. } => {
                    if !worker.try_submit_frame(message) {
                        pipe.queue_message(&Message::Error {
                            reason: REASON_DELIVERY,
                            native_error: 0,
                        })?;
                    }
                }
                Message::Reset { generation } => {
                    worker.request_reset_generation(generation);
                }
                Message::Close => return Ok(()),
                Message::Error { .. }
                | Message::Ping { .. }
                | Message::Grant { .. }
                | Message::Revoke { .. } => {
                    return Err(RunError::Protocol(
                        "message is invalid in the helper receive direction",
                    ));
                }
            }
        }
        if worker.failed() || worker.is_finished() {
            return Err(RunError::Worker(
                "delivery worker entered a terminal failure",
            ));
        }
        if let Some(challenge) = heartbeat
            .take_due_challenge(uptime_ms())
            .map_err(RunError::Protocol)?
        {
            pipe.queue_message(&Message::Ping {
                challenge: challenge.id,
            })?;
            // Start the reply deadline after queueing the ping.
            heartbeat.record_ping(challenge, uptime_ms());
        }
        drain_worker_output(pipe, worker)?;

        let wait_ms = heartbeat.next_deadline().map_or(u32::MAX, |deadline| {
            u32::try_from(deadline.saturating_sub(uptime_ms())).unwrap_or(u32::MAX - 1)
        });
        pipe.wait_and_service(
            parent.raw(),
            &[worker.thread_handle(), wakes.supervisor(), wakes.fault()],
            wait_ms,
        )?;
    }
}

fn finish_failed_transport(pipe: &mut OverlappedPipe) -> Result<(), RunError> {
    // A completed Close still ends the session cleanly. Other buffered frames cannot
    // authorize delivery once transport failure has been observed.
    if matches!(
        pipe.take_frame().map(decode_frame),
        Some(Ok(Message::Close))
    ) {
        return Ok(());
    }
    Err(io::Error::new(io::ErrorKind::BrokenPipe, "system input pipe failed").into())
}

fn drain_worker_output(pipe: &mut OverlappedPipe, worker: &DeliveryWorker) -> Result<(), RunError> {
    while let Some(output) = worker.try_recv_output() {
        match output {
            WorkerOutput::Message(message) => pipe.queue_message(&message)?,
            WorkerOutput::Settled => {}
        }
    }
    Ok(())
}

fn send_initial_error(
    pipe: &mut OverlappedPipe,
    parent: &ParentProcess,
    deadline: u64,
    reason: u32,
    native_error: u32,
) {
    let _ = pipe.queue_message(&Message::Error {
        reason,
        native_error,
    });
    let _ = pipe.flush_until(deadline, Some(parent.raw()));
}
