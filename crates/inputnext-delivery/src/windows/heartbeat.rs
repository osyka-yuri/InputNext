use super::power::{PowerLease, PowerSnapshot};

const LEASE_MS: u64 = 250;
const REPLY_INTERVAL_MS: u64 = 50;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub(super) struct PingChallenge {
    pub(super) id: u64,
    pub(super) power_epoch: u64,
}

#[derive(Debug)]
pub(super) struct Heartbeat {
    next_ping_at: u64,
    outstanding: Option<(PingChallenge, u64)>,
    lease: Option<PowerLease>,
    next_challenge: u64,
    power: PowerSnapshot,
}

impl Heartbeat {
    pub(super) const fn new(now_ms: u64, power: PowerSnapshot) -> Self {
        Self {
            next_ping_at: now_ms,
            outstanding: None,
            lease: None,
            next_challenge: 1,
            power,
        }
    }

    pub(super) fn observe_power(&mut self, power: PowerSnapshot, now_ms: u64) -> bool {
        if self.power == power {
            return false;
        }
        self.power = power;
        self.outstanding = None;
        self.lease = None;
        self.next_ping_at = now_ms;
        true
    }

    pub(super) fn expire(&mut self, now_ms: u64) -> Option<PowerLease> {
        if self
            .outstanding
            .is_some_and(|(_, issued_at)| now_ms.saturating_sub(issued_at) >= LEASE_MS)
        {
            self.outstanding = None;
            self.lease = None;
            self.next_ping_at = now_ms;
            return Some(PowerLease::none(self.power.epoch));
        }
        if self.lease.is_some_and(|lease| now_ms >= lease.deadline_ms) {
            self.lease = None;
            return Some(PowerLease::none(self.power.epoch));
        }
        None
    }

    pub(super) fn accept_pong(
        &mut self,
        challenge: u64,
        received_at: u64,
        current_power: PowerSnapshot,
    ) -> Option<PowerLease> {
        let (expected, issued_at) = self.outstanding?;
        if challenge != expected.id
            || expected.power_epoch != self.power.epoch
            || current_power != self.power
            || current_power.suspended
            || received_at.saturating_sub(issued_at) >= LEASE_MS
        {
            return None;
        }
        self.outstanding = None;
        let lease = PowerLease {
            deadline_ms: issued_at.saturating_add(LEASE_MS),
            epoch: expected.power_epoch,
        };
        self.lease = Some(lease);
        self.next_ping_at = received_at.saturating_add(REPLY_INTERVAL_MS);
        Some(lease)
    }

    pub(super) fn take_due_challenge(
        &mut self,
        now_ms: u64,
    ) -> Result<Option<PingChallenge>, &'static str> {
        if self.power.suspended || self.outstanding.is_some() || now_ms < self.next_ping_at {
            return Ok(None);
        }
        let challenge = self.next_challenge;
        self.next_challenge = challenge
            .checked_add(1)
            .ok_or("ping challenge sequence exhausted")?;
        Ok(Some(PingChallenge {
            id: challenge,
            power_epoch: self.power.epoch,
        }))
    }

    pub(super) const fn record_ping(&mut self, challenge: PingChallenge, issued_at: u64) {
        self.outstanding = Some((challenge, issued_at));
    }

    pub(super) fn next_deadline(&self) -> Option<u64> {
        if self.power.suspended {
            return None;
        }
        let ping_deadline = self
            .outstanding
            .map_or(self.next_ping_at, |(_, issued_at)| {
                issued_at.saturating_add(LEASE_MS)
            });
        Some(
            self.lease
                .map_or(ping_deadline, |lease| lease.deadline_ms.min(ping_deadline)),
        )
    }
}

#[cfg(test)]
mod tests {
    use super::{Heartbeat, PingChallenge};
    use crate::windows::power::{PowerLease, PowerSnapshot};

    fn awake(epoch: u64) -> PowerSnapshot {
        PowerSnapshot {
            epoch,
            suspended: false,
        }
    }

    fn suspended(epoch: u64) -> PowerSnapshot {
        PowerSnapshot {
            epoch,
            suspended: true,
        }
    }

    #[test]
    fn a_pong_renews_from_ping_issue_time_and_schedules_the_next_ping() {
        let mut heartbeat = Heartbeat::new(100, awake(0));
        let first = PingChallenge {
            id: 1,
            power_epoch: 0,
        };
        assert_eq!(heartbeat.take_due_challenge(100), Ok(Some(first)));
        heartbeat.record_ping(first, 103);
        assert_eq!(heartbeat.next_deadline(), Some(353));
        assert_eq!(heartbeat.accept_pong(2, 110, awake(0)), None);
        assert_eq!(
            heartbeat.accept_pong(1, 120, awake(0)),
            Some(PowerLease {
                deadline_ms: 353,
                epoch: 0
            })
        );
        assert_eq!(heartbeat.accept_pong(1, 125, awake(0)), None);
        assert_eq!(heartbeat.next_deadline(), Some(170));
        assert_eq!(heartbeat.take_due_challenge(169), Ok(None));
        assert_eq!(
            heartbeat.take_due_challenge(170),
            Ok(Some(PingChallenge {
                id: 2,
                power_epoch: 0
            }))
        );
    }

    #[test]
    fn a_pong_at_the_reply_deadline_is_late_and_the_next_ping_uses_a_new_challenge() {
        let mut heartbeat = Heartbeat::new(100, awake(0));
        let first = heartbeat.take_due_challenge(100).unwrap_or(None);
        assert_eq!(first.map(|challenge| challenge.id), Some(1));
        let Some(first) = first else {
            panic!("first challenge was not issued");
        };
        heartbeat.record_ping(first, 103);
        assert_eq!(heartbeat.expire(352), None);
        assert_eq!(heartbeat.accept_pong(1, 353, awake(0)), None);
        assert_eq!(heartbeat.expire(353), Some(PowerLease::none(0)));
        assert_eq!(heartbeat.next_deadline(), Some(353));
        let second = heartbeat.take_due_challenge(353).unwrap_or(None);
        assert_eq!(second.map(|challenge| challenge.id), Some(2));
        let Some(second) = second else {
            panic!("second challenge was not issued");
        };
        heartbeat.record_ping(second, 353);
        assert_eq!(heartbeat.accept_pong(1, 354, awake(0)), None);
        assert_eq!(
            heartbeat.accept_pong(2, 354, awake(0)),
            Some(PowerLease {
                deadline_ms: 603,
                epoch: 0
            })
        );
    }

    #[test]
    fn the_live_lease_can_expire_before_the_renewal_challenge() {
        let mut heartbeat = Heartbeat::new(100, awake(0));
        let first = heartbeat.take_due_challenge(100).unwrap_or(None);
        let Some(first) = first else {
            panic!("first challenge was not issued");
        };
        heartbeat.record_ping(first, 100);
        assert_eq!(
            heartbeat.accept_pong(1, 110, awake(0)),
            Some(PowerLease {
                deadline_ms: 350,
                epoch: 0
            })
        );
        let second = heartbeat.take_due_challenge(160).unwrap_or(None);
        let Some(second) = second else {
            panic!("renewal challenge was not issued");
        };
        heartbeat.record_ping(second, 160);

        assert_eq!(heartbeat.next_deadline(), Some(350));
        assert_eq!(heartbeat.expire(350), Some(PowerLease::none(0)));
        assert_eq!(heartbeat.next_deadline(), Some(410));
        assert_eq!(heartbeat.take_due_challenge(350), Ok(None));
        assert_eq!(
            heartbeat.accept_pong(2, 350, awake(0)),
            Some(PowerLease {
                deadline_ms: 410,
                epoch: 0
            })
        );
    }

    #[test]
    fn suspend_invalidates_old_challenges_and_rearm_uses_a_fresh_epoch_and_id() {
        let mut heartbeat = Heartbeat::new(100, awake(0));
        let stale = heartbeat.take_due_challenge(100).unwrap_or(None);
        let Some(stale) = stale else {
            panic!("initial challenge was not issued");
        };
        heartbeat.record_ping(stale, 100);

        assert!(heartbeat.observe_power(suspended(0), 200));
        assert_eq!(heartbeat.expire(201), None);
        assert_eq!(heartbeat.next_deadline(), None);
        assert_eq!(heartbeat.take_due_challenge(10_000), Ok(None));
        assert_eq!(heartbeat.accept_pong(stale.id, 201, suspended(0)), None);

        // Resume without observing the suspend is safe too: the epoch alone invalidates Pong.
        assert!(heartbeat.observe_power(awake(1), 10_001));
        assert_eq!(heartbeat.accept_pong(stale.id, 10_002, awake(1)), None);
        assert_eq!(
            heartbeat.take_due_challenge(10_001),
            Ok(Some(PingChallenge {
                id: 2,
                power_epoch: 1
            }))
        );
    }

    #[test]
    fn stale_pong_is_rejected_even_before_the_supervisor_observes_a_power_edge() {
        let mut heartbeat = Heartbeat::new(100, awake(7));
        let challenge = heartbeat.take_due_challenge(100).unwrap_or(None);
        let Some(challenge) = challenge else {
            panic!("initial challenge was not issued");
        };
        heartbeat.record_ping(challenge, 100);

        // The notification callback has already advanced the atomic epoch, but the supervisor
        // has not yet discarded its local challenge state.
        assert_eq!(heartbeat.accept_pong(challenge.id, 110, awake(8)), None);
        assert!(heartbeat.observe_power(awake(8), 111));
        assert_eq!(
            heartbeat.take_due_challenge(111),
            Ok(Some(PingChallenge {
                id: 2,
                power_epoch: 8
            }))
        );
    }
}
