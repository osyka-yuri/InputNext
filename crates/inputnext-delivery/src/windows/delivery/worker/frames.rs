use std::io;

use inputnext_delivery::{
    ApplyOutcome, DeliveryReducer, DragPhase, HeldUpdate, Message, Operation, SessionConfiguration,
    WheelAxis,
};

use super::super::super::native::qpc_is_fresh;

pub(super) const ACTIVITY_MAX_AGE_MS: u64 = 250;
// Pointer deltas become misleading quickly, so retain the shorter existing window.
pub(super) const POINTER_MOVE_MAX_AGE_MS: u64 = 20;
pub(super) const TAP_DRAG_MAX_INTERVAL_MS: u64 = 500;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub(super) enum FrameError {
    Rejected,
    ClockUnavailable,
    Completion,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub(super) struct PointerMove {
    pub(super) generation: u64,
    pub(super) captured_qpc: u64,
    pub(super) dx: i32,
    pub(super) dy: i32,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub(super) struct ScrollAction {
    pub(super) generation: u64,
    pub(super) captured_qpc: u64,
    pub(super) pointer_epoch: u64,
    pub(super) steps: i16,
    pub(super) axis: WheelAxis,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub(super) struct DragBeginAction {
    pub(super) operation: Operation,
    pub(super) generation: u64,
    pub(super) connection_id: u64,
    pub(super) captured_qpc: u64,
    pub(super) pointer_epoch: u64,
    pub(super) tap_token: u64,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub(super) enum FrameAction {
    PointerMove(PointerMove),
    Scroll(ScrollAction),
    DragDown(DragBeginAction),
    ClearContact(u64),
}

#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub(super) struct ObservationSanitization {
    pub(super) discard_effects: bool,
}

/// Drops expired impulse effects, but stale level snapshots recall their generation. Contact
/// invalidation survives even when its timestamp or optional gesture has expired.
pub(super) fn sanitize_observation(
    message: &mut Message,
    grant_qpc: u64,
    current_generation: Option<u64>,
    contact_epoch_current: bool,
    retry_pending: bool,
    configuration: &SessionConfiguration,
    read_qpc: &impl Fn() -> io::Result<(u64, u64)>,
) -> Result<ObservationSanitization, FrameError> {
    let Message::Observation(observation) = message else {
        return Ok(ObservationSanitization::default());
    };

    if current_generation != Some(observation.generation) {
        return Ok(ObservationSanitization::default());
    }

    let drop_touch = observation.held == HeldUpdate::DropTouch;
    let bare_drop_touch = drop_touch && observation.captured_qpc == 0;
    let drop_optional_for_retry = retry_pending && observation.held == HeldUpdate::Unchanged;
    let fresh = drop_optional_for_retry
        || bare_drop_touch
        || (observation.captured_qpc != 0
            && observation.captured_qpc >= grant_qpc
            && qpc_fresh(observation.captured_qpc, ACTIVITY_MAX_AGE_MS, read_qpc)?);

    if matches!(observation.held, HeldUpdate::Replace(_)) && !fresh {
        return Err(FrameError::Rejected);
    }

    let stale_wheel = !drop_optional_for_retry
        && observation.held == HeldUpdate::Unchanged
        && observation.wheel_edges != 0
        && !fresh;
    let stale_contact = !drop_optional_for_retry
        && observation.gesture.is_some()
        && (!fresh || !contact_epoch_current || bare_drop_touch);
    let strip_wheel = stale_wheel || (drop_optional_for_retry && observation.wheel_edges != 0);
    let strip_gesture = stale_contact || (drop_optional_for_retry && observation.gesture.is_some());
    let normalize_drop_touch = drop_touch
        && observation.captured_qpc != 0
        && (observation.gesture.is_none() || strip_gesture);
    if (strip_wheel || strip_gesture || normalize_drop_touch)
        && !configuration.allows_observation(observation)
    {
        return Err(FrameError::Rejected);
    }
    if strip_wheel {
        observation.wheel_edges = 0;
    }
    if strip_gesture {
        observation.gesture = None;
    }
    if drop_touch && observation.gesture.is_none() {
        observation.captured_qpc = 0;
    }
    Ok(ObservationSanitization {
        discard_effects: observation.held == HeldUpdate::Unchanged
            && observation.wheel_edges == 0
            && observation.gesture.is_none(),
    })
}

#[cfg(test)]
pub(super) fn apply_message(
    reducer: &mut DeliveryReducer,
    message: &Message,
    grant_qpc: u64,
    latest_frame_qpc: &mut Option<u64>,
    read_qpc: &impl Fn() -> io::Result<(u64, u64)>,
) -> Result<Option<FrameAction>, FrameError> {
    apply_message_with_epoch(reducer, message, grant_qpc, latest_frame_qpc, 0, read_qpc)
}

pub(super) fn apply_message_with_epoch(
    reducer: &mut DeliveryReducer,
    message: &Message,
    grant_qpc: u64,
    latest_frame_qpc: &mut Option<u64>,
    pointer_epoch: u64,
    read_qpc: &impl Fn() -> io::Result<(u64, u64)>,
) -> Result<Option<FrameAction>, FrameError> {
    match message {
        Message::Move { .. } => apply_pointer_move(reducer, message, grant_qpc, read_qpc),
        Message::Scroll { .. } => {
            apply_scroll(reducer, message, grant_qpc, pointer_epoch, read_qpc)
        }
        Message::Drag {
            phase: DragPhase::Begin,
            ..
        } => apply_drag_begin(reducer, message, grant_qpc, pointer_epoch, read_qpc),
        Message::Drag {
            phase: DragPhase::End | DragPhase::Cancel,
            ..
        }
        | Message::Baseline { .. }
        | Message::Retire { .. }
        | Message::PointerReady { .. }
        | Message::PointerLost { .. } => {
            apply_source_frame(reducer, message, grant_qpc, latest_frame_qpc, read_qpc)
        }
        _ => Err(FrameError::Rejected),
    }
}

fn apply_pointer_move(
    reducer: &mut DeliveryReducer,
    message: &Message,
    grant_qpc: u64,
    read_qpc: &impl Fn() -> io::Result<(u64, u64)>,
) -> Result<Option<FrameAction>, FrameError> {
    let Message::Move {
        generation,
        sequence,
        captured_qpc,
        dx,
        dy,
        ..
    } = *message
    else {
        return Err(FrameError::Rejected);
    };
    if reducer.generation() != Some(generation)
        || sequence == 0
        || captured_qpc < grant_qpc
        || !qpc_fresh(captured_qpc, POINTER_MOVE_MAX_AGE_MS, read_qpc)?
    {
        return Ok(None);
    }
    if reducer.apply(message).map_err(|_| FrameError::Rejected)? != ApplyOutcome::Applied {
        return Ok(None);
    }
    Ok(Some(FrameAction::PointerMove(PointerMove {
        generation,
        captured_qpc,
        dx,
        dy,
    })))
}

fn apply_scroll(
    reducer: &mut DeliveryReducer,
    message: &Message,
    grant_qpc: u64,
    pointer_epoch: u64,
    read_qpc: &impl Fn() -> io::Result<(u64, u64)>,
) -> Result<Option<FrameAction>, FrameError> {
    let Message::Scroll {
        generation,
        sequence,
        captured_qpc,
        ..
    } = *message
    else {
        return Err(FrameError::Rejected);
    };
    if reducer.generation() != Some(generation)
        || sequence == 0
        || captured_qpc < grant_qpc
        || !qpc_fresh(captured_qpc, POINTER_MOVE_MAX_AGE_MS, read_qpc)?
    {
        return Ok(None);
    }
    let ApplyOutcome::Scroll { steps, axis } =
        reducer.apply(message).map_err(|_| FrameError::Rejected)?
    else {
        return Ok(None);
    };
    Ok(Some(FrameAction::Scroll(ScrollAction {
        generation,
        captured_qpc,
        pointer_epoch,
        steps,
        axis,
    })))
}

fn apply_drag_begin(
    reducer: &mut DeliveryReducer,
    message: &Message,
    grant_qpc: u64,
    pointer_epoch: u64,
    read_qpc: &impl Fn() -> io::Result<(u64, u64)>,
) -> Result<Option<FrameAction>, FrameError> {
    let Message::Drag {
        generation,
        connection_id,
        sequence,
        captured_qpc,
        ..
    } = *message
    else {
        return Err(FrameError::Rejected);
    };
    if !reducer.is_current_frame(generation, sequence) {
        return Ok(None);
    }
    let (now, frequency) = read_qpc().map_err(|_| FrameError::ClockUnavailable)?;
    let ApplyOutcome::DragDown {
        operation,
        tap_token,
        tap_captured_qpc,
    } = reducer.apply(message).map_err(|_| FrameError::Rejected)?
    else {
        return Ok(None);
    };
    if generation == reducer.generation().unwrap_or_default()
        && captured_qpc >= grant_qpc
        && qpc_is_fresh(captured_qpc, now, frequency, ACTIVITY_MAX_AGE_MS)
        && qpc_interval_at_most(
            tap_captured_qpc,
            captured_qpc,
            frequency,
            TAP_DRAG_MAX_INTERVAL_MS,
        )
    {
        Ok(Some(FrameAction::DragDown(DragBeginAction {
            operation,
            generation,
            connection_id,
            captured_qpc,
            pointer_epoch,
            tap_token,
        })))
    } else {
        reducer
            .complete_operation(operation.id, false)
            .map_err(|_| FrameError::Completion)?;
        Ok(None)
    }
}

fn apply_source_frame(
    reducer: &mut DeliveryReducer,
    message: &Message,
    grant_qpc: u64,
    latest_frame_qpc: &mut Option<u64>,
    read_qpc: &impl Fn() -> io::Result<(u64, u64)>,
) -> Result<Option<FrameAction>, FrameError> {
    let (generation, observed_qpc, connection_id) = match *message {
        Message::Baseline {
            generation,
            captured_qpc,
            connection_id,
            ..
        }
        | Message::PointerReady {
            generation,
            captured_qpc,
            connection_id,
            ..
        } => (generation, Some(captured_qpc), connection_id),
        Message::Retire {
            generation,
            connection_id,
            ..
        }
        | Message::PointerLost {
            generation,
            connection_id,
            ..
        }
        | Message::Drag {
            generation,
            connection_id,
            ..
        } => (generation, None, connection_id),
        _ => return Err(FrameError::Rejected),
    };
    if reducer.generation() != Some(generation) {
        return Ok(None);
    }

    if let Some(captured_qpc) = observed_qpc
        && (captured_qpc < grant_qpc || !qpc_fresh(captured_qpc, ACTIVITY_MAX_AGE_MS, read_qpc)?)
    {
        return Err(FrameError::Rejected);
    }
    if reducer.apply(message).map_err(|_| FrameError::Rejected)? != ApplyOutcome::Applied {
        return Ok(None);
    }
    if let Some(captured_qpc) = observed_qpc
        && !matches!(message, Message::PointerReady { .. })
    {
        *latest_frame_qpc = Some(captured_qpc);
    }
    let clear_contact = match message {
        Message::Retire { .. }
        | Message::PointerLost { .. }
        | Message::Drag {
            phase: DragPhase::Cancel,
            ..
        } => Some(connection_id),
        _ => None,
    };
    Ok(clear_contact.map(FrameAction::ClearContact))
}

pub(super) fn qpc_fresh(
    captured_qpc: u64,
    max_age_ms: u64,
    read_qpc: &impl Fn() -> io::Result<(u64, u64)>,
) -> Result<bool, FrameError> {
    let (now, frequency) = read_qpc().map_err(|_| FrameError::ClockUnavailable)?;
    Ok(qpc_is_fresh(captured_qpc, now, frequency, max_age_ms))
}

fn qpc_interval_at_most(earlier: u64, later: u64, frequency: u64, max_age_ms: u64) -> bool {
    earlier != 0
        && frequency != 0
        && later >= earlier
        && (u128::from(later - earlier) * 1_000) <= (u128::from(frequency) * u128::from(max_age_ms))
}
