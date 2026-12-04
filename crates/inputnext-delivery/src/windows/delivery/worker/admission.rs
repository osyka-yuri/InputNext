use super::super::super::power::PowerSnapshot;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub(super) struct ObservedAuthority {
    pub(super) focus_epoch: u64,
    pub(super) revoke_epoch: u64,
    pub(super) power: PowerSnapshot,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub(super) struct ControlSnapshot {
    pub(super) authority: ObservedAuthority,
    pub(super) accepting: bool,
    pub(super) lease_until_ms: u64,
    pub(super) lease_epoch: u64,
    pub(super) power_stable: bool,
    pub(super) wake_failed: bool,
    pub(super) reset_generation: u64,
}

impl ControlSnapshot {
    pub(super) fn allows_delivery(self, seen_power: PowerSnapshot, now_ms: u64) -> bool {
        self.accepting
            && self.power_stable
            && !self.wake_failed
            && self.authority.power == seen_power
            && !self.authority.power.suspended
            && self.lease_epoch == self.authority.power.epoch
            && self.lease_until_ms > now_ms
    }

    pub(super) fn is_current(self, seen: ObservedAuthority, now_ms: u64) -> bool {
        self.authority == seen && self.allows_delivery(seen.power, now_ms)
    }

    pub(super) fn stable_during_probe(self, after: Self) -> bool {
        // A renewal can extend the same lease while a native target check is running.
        self.accepting
            && after.accepting
            && self.power_stable
            && after.power_stable
            && self.authority == after.authority
            && self.lease_epoch == after.lease_epoch
            && !self.wake_failed
            && !after.wake_failed
    }
}
