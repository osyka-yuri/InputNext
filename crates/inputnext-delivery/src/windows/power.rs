#![allow(
    unsafe_code,
    reason = "This module registers the documented suspend/resume callback and signals private Win32 events."
)]

use std::io;
use std::sync::Arc;
use std::sync::OnceLock;
use std::sync::atomic::{AtomicU64, Ordering};

use windows_sys::Win32::Foundation::{ERROR_INVALID_HANDLE, ERROR_SUCCESS};
use windows_sys::Win32::System::Power::{
    DEVICE_NOTIFY_SUBSCRIBE_PARAMETERS, PowerRegisterSuspendResumeNotification,
    PowerUnregisterSuspendResumeNotification,
};
use windows_sys::Win32::UI::WindowsAndMessaging::{
    DEVICE_NOTIFY_CALLBACK, PBT_APMRESUMEAUTOMATIC, PBT_APMSUSPEND,
};

use super::native::WakeEvents;

const SUSPENDED_BIT: u64 = 1;
const MAX_POWER_EPOCH: u64 = u64::MAX >> 1;

static CALLBACK_CONTEXT: OnceLock<CallbackContext> = OnceLock::new();

#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub(super) struct PowerSnapshot {
    pub(super) epoch: u64,
    pub(super) suspended: bool,
}

#[derive(Debug, Default)]
pub(super) struct PowerState {
    packed: AtomicU64,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub(super) struct PowerLease {
    pub(super) deadline_ms: u64,
    pub(super) epoch: u64,
}

impl PowerLease {
    pub(super) const fn none(epoch: u64) -> Self {
        Self {
            deadline_ms: 0,
            epoch,
        }
    }
}

impl PowerState {
    pub(super) fn snapshot(&self) -> PowerSnapshot {
        let packed = self.packed.load(Ordering::Acquire);
        PowerSnapshot {
            epoch: packed >> 1,
            suspended: packed & SUSPENDED_BIT != 0,
        }
    }

    pub(super) fn observe_notification(&self, notification_type: u32) -> bool {
        if notification_type == PBT_APMSUSPEND {
            self.suspend()
        } else if notification_type == PBT_APMRESUMEAUTOMATIC {
            self.resume_automatically()
        } else {
            // In particular, PBT_APMRESUMESUSPEND is only a follow-up hint.
            false
        }
    }

    fn suspend(&self) -> bool {
        self.update(|current| current | SUSPENDED_BIT)
    }

    fn resume_automatically(&self) -> bool {
        self.update(|current| {
            let epoch = current >> 1;
            if epoch == MAX_POWER_EPOCH {
                // Epoch exhaustion fails closed by leaving the observer suspended.
                current | SUSPENDED_BIT
            } else {
                (epoch + 1) << 1
            }
        })
    }

    fn update(&self, next: impl Fn(u64) -> u64) -> bool {
        let mut current = self.packed.load(Ordering::Acquire);
        loop {
            let updated = next(current);
            if current == updated {
                return false;
            }
            match self.packed.compare_exchange_weak(
                current,
                updated,
                Ordering::AcqRel,
                Ordering::Acquire,
            ) {
                Ok(_) => return true,
                Err(observed) => current = observed,
            }
        }
    }
}

#[derive(Debug)]
struct CallbackContext {
    state: Arc<PowerState>,
    wakes: Arc<WakeEvents>,
}

#[derive(Debug)]
pub(super) struct PowerMonitor {
    state: Arc<PowerState>,
    registration: Option<isize>,
}

impl PowerMonitor {
    pub(super) fn register(wakes: Arc<WakeEvents>) -> io::Result<Self> {
        let state = Arc::new(PowerState::default());
        let context = CallbackContext {
            state: Arc::clone(&state),
            wakes,
        };
        CALLBACK_CONTEXT
            .set(context)
            .map_err(|_| io::Error::other("power notification context already initialized"))?;

        let mut parameters = DEVICE_NOTIFY_SUBSCRIBE_PARAMETERS {
            Callback: Some(suspend_resume_callback),
            Context: std::ptr::null_mut(),
        };
        let mut registration = std::ptr::null_mut();
        // SAFETY: parameters stay live for the call; the registered callback uses only the
        // process-scoped CALLBACK_CONTEXT, which owns the wake events for process lifetime.
        let status = unsafe {
            PowerRegisterSuspendResumeNotification(
                DEVICE_NOTIFY_CALLBACK,
                (&raw mut parameters).cast(),
                &raw mut registration,
            )
        };
        Ok(Self {
            state,
            registration: Some(checked_registration_handle(status, registration)?),
        })
    }

    pub(super) fn state(&self) -> Arc<PowerState> {
        Arc::clone(&self.state)
    }

    pub(super) fn snapshot(&self) -> PowerSnapshot {
        self.state.snapshot()
    }

    pub(super) fn unregister(&mut self) -> io::Result<()> {
        let Some(registration) = self.registration.take() else {
            return Ok(());
        };
        // SAFETY: this handle came from a successful registration and is consumed once.
        let status = unsafe { PowerUnregisterSuspendResumeNotification(registration) };
        if status == ERROR_SUCCESS {
            Ok(())
        } else {
            Err(io::Error::from_raw_os_error(status.cast_signed()))
        }
    }
}

impl Drop for PowerMonitor {
    fn drop(&mut self) {
        let _ = self.unregister();
    }
}

fn checked_registration_handle(
    status: u32,
    registration: *mut core::ffi::c_void,
) -> io::Result<isize> {
    if status != ERROR_SUCCESS {
        return Err(io::Error::from_raw_os_error(status.cast_signed()));
    }
    if registration.is_null() {
        return Err(io::Error::other(
            "power notification registration returned no handle",
        ));
    }
    Ok(registration as isize)
}

unsafe extern "system" fn suspend_resume_callback(
    _context: *const core::ffi::c_void,
    notification_type: u32,
    _setting: *const core::ffi::c_void,
) -> u32 {
    let Some(context) = CALLBACK_CONTEXT.get() else {
        return ERROR_INVALID_HANDLE;
    };
    let changed = context.state.observe_notification(notification_type);
    if !changed {
        return ERROR_SUCCESS;
    }

    context.wakes.wake_delivery();
    context.wakes.wake_supervisor();
    context.wakes.failure_code().unwrap_or(ERROR_SUCCESS)
}

#[cfg(test)]
mod tests {
    use std::io;

    use super::{PowerSnapshot, PowerState};
    use windows_sys::Win32::UI::WindowsAndMessaging::PBT_APMRESUMESUSPEND;

    #[test]
    fn suspend_resume_bursts_remain_visible_in_the_final_epoch() {
        let state = PowerState::default();
        assert_eq!(state.snapshot(), PowerSnapshot::default());

        assert!(state.suspend());
        assert_eq!(
            state.snapshot(),
            PowerSnapshot {
                epoch: 0,
                suspended: true
            }
        );
        assert!(!state.suspend());
        assert!(state.resume_automatically());

        // The consumer can miss the suspended phase but still observes a new awake epoch.
        assert_eq!(
            state.snapshot(),
            PowerSnapshot {
                epoch: 1,
                suspended: false
            }
        );
        assert!(state.suspend());
        assert!(state.resume_automatically());
        assert_eq!(state.snapshot().epoch, 2);
    }

    #[test]
    fn an_automatic_resume_without_an_observed_suspend_still_invalidates_the_epoch() {
        let state = PowerState::default();
        assert!(state.resume_automatically());
        assert_eq!(
            state.snapshot(),
            PowerSnapshot {
                epoch: 1,
                suspended: false
            }
        );
    }

    #[test]
    fn a_user_activity_resume_hint_does_not_change_power_state() {
        let state = PowerState::default();
        let before = state.snapshot();
        assert!(!state.observe_notification(PBT_APMRESUMESUSPEND));
        assert_eq!(state.snapshot(), before);
    }

    #[test]
    fn registration_errors_are_activation_failures() {
        assert!(
            super::checked_registration_handle(
                windows_sys::Win32::Foundation::ERROR_ACCESS_DENIED,
                std::ptr::null_mut(),
            )
            .is_err()
        );
        assert!(super::checked_registration_handle(0, std::ptr::null_mut()).is_err());
    }

    #[test]
    fn callback_context_and_wake_events_remain_live_after_unregistration() -> io::Result<()> {
        use std::os::windows::io::AsRawHandle;
        use std::sync::Arc;

        use windows_sys::Win32::Foundation::{WAIT_OBJECT_0, WAIT_TIMEOUT};
        use windows_sys::Win32::System::Threading::WaitForSingleObject;
        use windows_sys::Win32::UI::WindowsAndMessaging::PBT_APMSUSPEND;

        let wakes = Arc::new(super::WakeEvents::new()?);
        let callback_wakes = Arc::downgrade(&wakes);
        let mut monitor = super::PowerMonitor::register(Arc::clone(&wakes))?;
        let delivery = wakes.delivery();
        let supervisor = wakes.supervisor();

        let callback = std::thread::spawn(|| {
            // SAFETY: the static callback context owns the wake events for this process.
            unsafe {
                super::suspend_resume_callback(std::ptr::null(), PBT_APMSUSPEND, std::ptr::null())
            }
        });
        let callback_status = callback
            .join()
            .map_err(|_| io::Error::other("test callback panicked"))?;
        assert_eq!(callback_status, super::ERROR_SUCCESS);
        assert_eq!(
            unsafe { WaitForSingleObject(delivery.as_raw_handle().cast(), 0) },
            WAIT_OBJECT_0
        );
        assert_eq!(
            unsafe { WaitForSingleObject(supervisor.as_raw_handle().cast(), 0) },
            WAIT_OBJECT_0
        );

        monitor.unregister()?;
        drop(monitor);
        drop(wakes);
        // A callback already in flight or arriving after unregister still uses static storage.
        assert_eq!(
            unsafe {
                super::suspend_resume_callback(
                    std::ptr::null(),
                    super::PBT_APMRESUMEAUTOMATIC,
                    std::ptr::null(),
                )
            },
            super::ERROR_SUCCESS
        );
        let wakes = callback_wakes
            .upgrade()
            .ok_or_else(|| io::Error::other("callback lost its wake events"))?;
        let delivery = wakes.delivery();
        let supervisor = wakes.supervisor();
        assert_eq!(
            unsafe { WaitForSingleObject(delivery.as_raw_handle().cast(), 0) },
            WAIT_OBJECT_0
        );
        assert_eq!(
            unsafe { WaitForSingleObject(supervisor.as_raw_handle().cast(), 0) },
            WAIT_OBJECT_0
        );
        assert_eq!(
            unsafe { WaitForSingleObject(delivery.as_raw_handle().cast(), 0) },
            WAIT_TIMEOUT
        );
        Ok(())
    }
}
