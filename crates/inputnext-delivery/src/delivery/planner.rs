//! Fixed-capacity precedence graph for one admitted input observation.

use crate::targets::{Action, TARGET_COUNT, Target, WheelDirection};

pub(super) const MAX_NODES: usize = crate::wire::MAX_ACTIONS;
const NO_NODE: u8 = u8::MAX;
const PHYSICAL_CLAIM: u8 = 1;
const CONTACT_CLAIM: u8 = 2;
const TAP_CANDIDATE: u8 = 4;

#[derive(Clone, Copy)]
pub(super) enum BindingOrigin {
    Physical,
    Contact { tap_candidate: bool },
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub(super) enum PlannedAction {
    Held(Target),
    Wheel(WheelDirection),
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
struct Node {
    action: PlannedAction,
    binding_id: u8,
    action_index: u8,
    claims: u8,
    done: bool,
}

impl Node {
    const EMPTY: Self = Self {
        action: PlannedAction::Wheel(WheelDirection::Up),
        binding_id: 0,
        action_index: 0,
        claims: 0,
        done: true,
    };
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
struct Edge {
    from: u8,
    to: u8,
    next_from: u8,
}

impl Edge {
    const EMPTY: Self = Self {
        from: 0,
        to: 0,
        next_from: NO_NODE,
    };
}

/// A bounded DAG. Rules are added in canonical catalogue order; an edge that would close a
/// cycle is omitted, so earlier rule order has precedence over later conflicting constraints.
#[derive(Clone, Debug)]
pub(super) struct Plan {
    nodes: [Node; MAX_NODES],
    node_count: usize,
    edges: [Edge; MAX_NODES],
    edge_count: usize,
    first_edge: [u8; MAX_NODES],
    node_by_target: [u8; TARGET_COUNT],
    has_backward_edge: bool,
    unresolved_contact_nodes: usize,
    order: [u8; MAX_NODES],
    order_count: usize,
    cursor: usize,
}

impl Plan {
    pub(super) const fn new() -> Self {
        Self {
            nodes: [Node::EMPTY; MAX_NODES],
            node_count: 0,
            edges: [Edge::EMPTY; MAX_NODES],
            edge_count: 0,
            first_edge: [NO_NODE; MAX_NODES],
            node_by_target: [NO_NODE; TARGET_COUNT],
            has_backward_edge: false,
            unresolved_contact_nodes: 0,
            order: [0; MAX_NODES],
            order_count: 0,
            cursor: 0,
        }
    }

    /// Adds one activated rule's ordered action list. Held targets are shared nodes, while each
    /// wheel action keeps its own occurrence. Already-satisfied held actions are transparent in
    /// the precedence chain: they require no operation and cannot hold a later action back.
    pub(super) fn add_binding(
        &mut self,
        binding_id: u8,
        actions: &[Action],
        origin: BindingOrigin,
        mut already_satisfied: impl FnMut(Target) -> bool,
    ) -> bool {
        let (claim, tap_candidate) = match origin {
            BindingOrigin::Physical => (PHYSICAL_CLAIM, false),
            BindingOrigin::Contact { tap_candidate } => (CONTACT_CLAIM, tap_candidate),
        };
        let mut previous = None;
        for (action_index, action) in actions.iter().copied().enumerate() {
            let Ok(action_index) = u8::try_from(action_index) else {
                return false;
            };
            let (planned, is_tap) = match action {
                Action::Held(target) => {
                    if already_satisfied(target) {
                        continue;
                    }
                    (
                        PlannedAction::Held(target),
                        tap_candidate && target.is_left_mouse(),
                    )
                }
                Action::Wheel(direction) => (PlannedAction::Wheel(direction), false),
            };
            let claims = claim | (u8::from(is_tap) * TAP_CANDIDATE);
            let Some(node) = self.find_or_add_node(planned, binding_id, action_index, claims)
            else {
                return false;
            };
            if let Some(previous) = previous {
                self.add_edge(previous, node);
            }
            previous = Some(node);
        }
        true
    }

    fn find_or_add_node(
        &mut self,
        action: PlannedAction,
        binding_id: u8,
        action_index: u8,
        claims: u8,
    ) -> Option<u8> {
        let contact = claims & CONTACT_CLAIM != 0;
        let existing = match action {
            PlannedAction::Held(target) => {
                let index = self.node_by_target[target.index()];
                (index != NO_NODE).then_some(usize::from(index))
            }
            PlannedAction::Wheel(_) => None,
        };
        if let Some(index) = existing {
            let node = &mut self.nodes[index];
            let had_contact = node.claims & CONTACT_CLAIM != 0;
            node.claims |= claims;
            if contact && !had_contact && !node.done {
                self.unresolved_contact_nodes += 1;
            }
            return u8::try_from(index).ok();
        }
        if self.node_count == MAX_NODES {
            return None;
        }
        let index = self.node_count;
        self.nodes[index] = Node {
            action,
            binding_id,
            action_index,
            claims,
            done: false,
        };
        if contact {
            self.unresolved_contact_nodes += 1;
        }
        if let PlannedAction::Held(target) = action {
            self.node_by_target[target.index()] = u8::try_from(index).ok()?;
        }
        self.node_count += 1;
        u8::try_from(index).ok()
    }

    fn add_edge(&mut self, from: u8, to: u8) {
        if from == to {
            return;
        }
        if self.find_edge(from, to).is_some() {
            return;
        }
        let backward = !self.precedes(usize::from(from), usize::from(to));
        if self.edge_count == MAX_NODES
            || ((backward || self.has_backward_edge) && self.path_exists(to, from))
        {
            return;
        }
        let index = self.edge_count;
        let next_from = self.first_edge[usize::from(from)];
        self.edges[index] = Edge {
            from,
            to,
            next_from,
        };
        let Ok(edge_index) = u8::try_from(index) else {
            return;
        };
        self.first_edge[usize::from(from)] = edge_index;
        self.edge_count += 1;
        self.has_backward_edge |= backward;
    }

    fn find_edge(&self, from: u8, to: u8) -> Option<u8> {
        let mut edge = self.first_edge[usize::from(from)];
        while edge != NO_NODE {
            let item = self.edges[usize::from(edge)];
            if item.to == to {
                return Some(edge);
            }
            edge = item.next_from;
        }
        None
    }

    fn path_exists(&self, from: u8, to: u8) -> bool {
        let mut seen = [false; MAX_NODES];
        let mut stack = [0_u8; MAX_NODES];
        let mut length = 1;
        stack[0] = from;
        seen[usize::from(from)] = true;
        while length > 0 {
            length -= 1;
            let current = stack[length];
            if current == to {
                return true;
            }
            let mut edge = self.first_edge[usize::from(current)];
            while edge != NO_NODE {
                let item = self.edges[usize::from(edge)];
                if !seen[usize::from(item.to)] {
                    seen[usize::from(item.to)] = true;
                    stack[length] = item.to;
                    length += 1;
                }
                edge = item.next_from;
            }
        }
        false
    }

    /// Freezes a deterministic order. If every edge points forward under the stable ready-node
    /// rank, the rank order is already the Kahn result; otherwise use stable Kahn selection.
    pub(super) fn finalize(&mut self) -> bool {
        self.finalize_with_fast_path(true)
    }

    fn finalize_with_fast_path(&mut self, allow_fast_path: bool) -> bool {
        self.cursor = 0;
        if allow_fast_path && self.node_count <= 1 {
            self.order[0] = 0;
            self.order_count = self.node_count;
            return true;
        }

        self.order_count = 0;
        if allow_fast_path && !self.has_backward_edge {
            for node in self.node_by_target {
                if node != NO_NODE {
                    self.order[self.order_count] = node;
                    self.order_count += 1;
                }
            }
            for index in 0..self.node_count {
                if matches!(self.nodes[index].action, PlannedAction::Wheel(_)) {
                    let Ok(index) = u8::try_from(index) else {
                        return false;
                    };
                    self.order[self.order_count] = index;
                    self.order_count += 1;
                }
            }
            return self.order_count == self.node_count;
        }

        let mut indegree = [0_u16; MAX_NODES];
        for edge in &self.edges[..self.edge_count] {
            indegree[usize::from(edge.to)] += 1;
        }
        let mut emitted = [false; MAX_NODES];
        while self.order_count < self.node_count {
            let mut chosen = None;
            for index in 0..self.node_count {
                if !emitted[index]
                    && indegree[index] == 0
                    && chosen.is_none_or(|current| self.precedes(index, current))
                {
                    chosen = Some(index);
                }
            }
            let Some(chosen) = chosen else {
                return false;
            };
            emitted[chosen] = true;
            let Ok(node_id) = u8::try_from(chosen) else {
                return false;
            };
            self.order[self.order_count] = node_id;
            self.order_count += 1;
            let mut edge = self.first_edge[chosen];
            while edge != NO_NODE {
                let item = self.edges[usize::from(edge)];
                indegree[usize::from(item.to)] -= 1;
                edge = item.next_from;
            }
        }
        true
    }

    fn precedes(&self, left: usize, right: usize) -> bool {
        match (self.nodes[left].action, self.nodes[right].action) {
            (PlannedAction::Held(a), PlannedAction::Held(b)) => a.index() < b.index(),
            (PlannedAction::Held(_), PlannedAction::Wheel(_)) => true,
            (PlannedAction::Wheel(_), PlannedAction::Held(_)) => false,
            (PlannedAction::Wheel(_), PlannedAction::Wheel(_)) => {
                (self.nodes[left].binding_id, self.nodes[left].action_index)
                    < (self.nodes[right].binding_id, self.nodes[right].action_index)
            }
        }
    }

    pub(super) fn next_node(&mut self) -> Option<u8> {
        self.advance_done();
        (self.cursor < self.order_count).then(|| self.order[self.cursor])
    }

    fn advance_done(&mut self) {
        while self.cursor < self.order_count
            && self.nodes[usize::from(self.order[self.cursor])].done
        {
            self.cursor += 1;
        }
    }

    pub(super) fn action(&self, index: u8) -> PlannedAction {
        self.nodes[usize::from(index)].action
    }

    pub(super) fn node(&self, index: u8) -> NodeView {
        let node = self.nodes[usize::from(index)];
        NodeView {
            claims: node.claims,
        }
    }

    pub(super) fn mark_done(&mut self, index: u8) {
        let node = &mut self.nodes[usize::from(index)];
        if !node.done && node.is_contact() {
            self.unresolved_contact_nodes -= 1;
        }
        node.done = true;
        self.advance_done();
    }

    pub(super) fn mark_pending(&mut self, index: u8) {
        let node = &mut self.nodes[usize::from(index)];
        if node.done && node.is_contact() {
            self.unresolved_contact_nodes += 1;
        }
        node.done = false;
    }

    pub(super) fn has_unresolved_contact_nodes(&self) -> bool {
        self.unresolved_contact_nodes != 0
    }

    pub(super) fn cancel_contact(&mut self) {
        for node in &mut self.nodes[..self.node_count] {
            if node.is_contact() {
                if !node.done {
                    self.unresolved_contact_nodes -= 1;
                }
                node.claims &= !CONTACT_CLAIM;
                if !node.is_physical() {
                    node.done = true;
                }
            }
        }
        self.advance_done();
    }

    pub(super) fn finish_contact(&mut self) {
        for node in &mut self.nodes[..self.node_count] {
            node.claims &= !CONTACT_CLAIM;
        }
        self.unresolved_contact_nodes = 0;
        // The frozen order is retained; cancellation only filters contact-only nodes.
    }

    pub(super) fn is_settled(&mut self) -> bool {
        self.advance_done();
        self.cursor == self.order_count
    }

    pub(super) fn clear(&mut self) {
        for (index, node) in self.nodes[..self.node_count].iter().enumerate() {
            self.first_edge[index] = NO_NODE;
            if let PlannedAction::Held(target) = node.action {
                self.node_by_target[target.index()] = NO_NODE;
            }
        }
        self.node_count = 0;
        self.edge_count = 0;
        self.has_backward_edge = false;
        self.unresolved_contact_nodes = 0;
        self.order_count = 0;
        self.cursor = 0;
    }
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub(super) struct NodeView {
    claims: u8,
}

impl NodeView {
    pub(super) const fn is_physical(self) -> bool {
        self.claims & PHYSICAL_CLAIM != 0
    }

    pub(super) const fn is_contact(self) -> bool {
        self.claims & CONTACT_CLAIM != 0
    }

    pub(super) const fn is_tap_candidate(self) -> bool {
        self.claims & TAP_CANDIDATE != 0
    }
}

impl Node {
    const fn is_physical(self) -> bool {
        self.claims & PHYSICAL_CLAIM != 0
    }

    const fn is_contact(self) -> bool {
        self.claims & CONTACT_CLAIM != 0
    }
}

#[cfg(test)]
mod tests {
    #![allow(
        clippy::expect_used,
        clippy::unwrap_used,
        clippy::cast_possible_truncation,
        reason = "Planner test vectors are bounded by their fixed generated fixtures."
    )]

    use super::{BindingOrigin, MAX_NODES, Plan, PlannedAction};
    use crate::KeyCode;
    use crate::targets::{Action, Target, WheelDirection};
    use std::vec;
    use std::vec::Vec;

    fn key(id: u16) -> Target {
        Target::Key(KeyCode::new(id).expect("valid test key"))
    }

    fn drain(plan: &mut Plan) -> Vec<PlannedAction> {
        assert!(plan.finalize());
        drain_finalized(plan)
    }

    fn drain_general(plan: &mut Plan) -> Vec<PlannedAction> {
        assert!(plan.finalize_with_fast_path(false));
        drain_finalized(plan)
    }

    fn drain_finalized(plan: &mut Plan) -> Vec<PlannedAction> {
        let mut result = Vec::new();
        while let Some(index) = plan.next_node() {
            result.push(plan.action(index));
            plan.mark_done(index);
        }
        result
    }

    #[test]
    fn cycle_rejects_only_the_later_conflicting_edge() {
        let mut plan = Plan::new();
        plan.add_binding(
            0,
            &[Action::Held(key(1)), Action::Held(key(2))],
            BindingOrigin::Physical,
            |_| false,
        );
        plan.add_binding(
            1,
            &[Action::Held(key(2)), Action::Held(key(1))],
            BindingOrigin::Physical,
            |_| false,
        );
        assert_eq!(
            drain(&mut plan),
            vec![PlannedAction::Held(key(1)), PlannedAction::Held(key(2))]
        );
    }

    #[test]
    fn satisfied_held_actions_are_transparent_in_action_order() {
        let mut plan = Plan::new();
        plan.add_binding(
            0,
            &[
                Action::Held(key(5)),
                Action::Held(key(1)),
                Action::Held(key(3)),
            ],
            BindingOrigin::Physical,
            |target| target == key(1),
        );
        assert_eq!(
            drain(&mut plan),
            vec![PlannedAction::Held(key(5)), PlannedAction::Held(key(3))]
        );
    }

    #[test]
    fn wheel_occurrences_are_distinct_and_ready_order_is_stable() {
        let mut plan = Plan::new();
        plan.add_binding(
            0,
            &[Action::Wheel(WheelDirection::Down), Action::Held(key(4))],
            BindingOrigin::Physical,
            |_| false,
        );
        plan.add_binding(
            1,
            &[Action::Wheel(WheelDirection::Up)],
            BindingOrigin::Physical,
            |_| false,
        );
        assert_eq!(
            drain(&mut plan),
            vec![
                PlannedAction::Wheel(WheelDirection::Down),
                PlannedAction::Held(key(4)),
                PlannedAction::Wheel(WheelDirection::Up),
            ]
        );
    }

    #[test]
    fn contact_cancellation_keeps_physical_nodes_and_frozen_suffix_order() {
        let mut plan = Plan::new();
        plan.add_binding(
            0,
            &[Action::Held(key(1)), Action::Held(key(2))],
            BindingOrigin::Physical,
            |_| false,
        );
        plan.add_binding(
            4,
            &[Action::Held(key(2)), Action::Wheel(WheelDirection::Up)],
            BindingOrigin::Contact {
                tap_candidate: false,
            },
            |_| false,
        );
        assert!(plan.finalize());
        plan.cancel_contact();
        assert_eq!(
            drain(&mut plan),
            vec![PlannedAction::Held(key(1)), PlannedAction::Held(key(2))]
        );
    }

    #[test]
    fn generated_orders_match_a_simple_reference_kahn_planner() {
        let mut seed = 0x9e37_79b9_u32;
        for case in 0..96_u16 {
            let node_count = 2 + usize::from(case % 9);
            let mut rule_lengths = [0_usize; 8];
            let mut rule_actions = [[Action::Wheel(WheelDirection::Up); 6]; 8];
            let mut plan = Plan::new();
            for rule in 0..8 {
                let length = 1 + next(&mut seed) as usize % 6;
                rule_lengths[rule] = length;
                for action in &mut rule_actions[rule][..length] {
                    let value = next(&mut seed) as usize % node_count;
                    *action = if value.is_multiple_of(3) {
                        Action::Wheel(WheelDirection::Down)
                    } else {
                        Action::Held(key(u16::try_from(value + 1).expect("key ID")))
                    };
                }
                plan.add_binding(
                    u8::try_from(rule).expect("binding ID"),
                    &rule_actions[rule][..length],
                    BindingOrigin::Physical,
                    |_| false,
                );
            }
            let expected = reference_order(&rule_actions, &rule_lengths);
            let fast = drain(&mut plan.clone());
            let common = drain_general(&mut plan);
            assert_eq!(
                fast, common,
                "fast/common paths differ in generated case {case}"
            );
            assert_eq!(
                fast, expected,
                "planner differs from reference in case {case}"
            );
            assert!(fast.len() <= MAX_NODES);
        }
    }

    #[test]
    fn scalar_disjoint_and_overlapping_rules_match_both_planners() {
        let rules = [
            [
                Action::Held(key(4)),
                Action::Wheel(WheelDirection::Down),
                Action::Wheel(WheelDirection::Up),
                Action::Wheel(WheelDirection::Left),
                Action::Wheel(WheelDirection::Right),
                Action::Wheel(WheelDirection::Down),
            ],
            [
                Action::Held(key(1)),
                Action::Held(key(2)),
                Action::Wheel(WheelDirection::Up),
                Action::Wheel(WheelDirection::Up),
                Action::Wheel(WheelDirection::Up),
                Action::Wheel(WheelDirection::Up),
            ],
            [
                Action::Held(key(2)),
                Action::Held(key(4)),
                Action::Wheel(WheelDirection::Left),
                Action::Wheel(WheelDirection::Left),
                Action::Wheel(WheelDirection::Left),
                Action::Wheel(WheelDirection::Left),
            ],
            [
                Action::Held(key(7)),
                Action::Wheel(WheelDirection::Right),
                Action::Wheel(WheelDirection::Right),
                Action::Wheel(WheelDirection::Right),
                Action::Wheel(WheelDirection::Right),
                Action::Wheel(WheelDirection::Right),
            ],
        ];
        let lengths = [3, 2, 3, 1];
        let mut plan = Plan::new();
        for (binding, (actions, length)) in rules.iter().zip(lengths).enumerate() {
            assert!(plan.add_binding(
                u8::try_from(binding).expect("binding ID"),
                &actions[..length],
                BindingOrigin::Physical,
                |_| false,
            ));
        }
        let expected = reference_order(&rules, &lengths);
        let fast = drain(&mut plan.clone());
        let common = drain_general(&mut plan);
        assert_eq!(fast, common);
        assert_eq!(fast, expected);
    }

    #[test]
    fn full_action_capacity_keeps_every_wheel_occurrence_distinct() {
        let actions = [Action::Wheel(WheelDirection::Right); MAX_NODES];
        let mut plan = Plan::new();
        assert!(plan.add_binding(0, &actions, BindingOrigin::Physical, |_| false));
        let ordered = drain(&mut plan);
        assert_eq!(ordered.len(), MAX_NODES);
        assert!(
            ordered
                .iter()
                .all(|action| *action == PlannedAction::Wheel(WheelDirection::Right))
        );
    }

    fn reference_order<const RULES: usize>(
        rules: &[[Action; 6]; RULES],
        lengths: &[usize; RULES],
    ) -> Vec<PlannedAction> {
        let mut nodes = Vec::new();
        let mut edge_lists: Vec<Vec<usize>> = Vec::new();
        let mut ranks = Vec::new();
        for (rule, actions) in rules.iter().enumerate() {
            let mut previous = None;
            for (action_index, action) in actions.iter().copied().take(lengths[rule]).enumerate() {
                let planned = match action {
                    Action::Held(target) => PlannedAction::Held(target),
                    Action::Wheel(direction) => PlannedAction::Wheel(direction),
                };
                let index = match planned {
                    PlannedAction::Held(target) => nodes
                        .iter()
                        .position(|item| *item == PlannedAction::Held(target))
                        .unwrap_or_else(|| {
                            nodes.push(planned);
                            edge_lists.push(Vec::new());
                            ranks.push((0_u8, target.index(), 0_usize, 0_usize));
                            nodes.len() - 1
                        }),
                    PlannedAction::Wheel(_) => {
                        nodes.push(planned);
                        edge_lists.push(Vec::new());
                        ranks.push((1_u8, 0_usize, rule, action_index));
                        nodes.len() - 1
                    }
                };
                if let Some(from) = previous
                    && from != index
                    && !reachable(&edge_lists, index, from)
                {
                    edge_lists[from].push(index);
                }
                previous = Some(index);
            }
        }
        let mut result = Vec::new();
        let mut done = vec![false; nodes.len()];
        while result.len() < nodes.len() {
            let chosen = (0..nodes.len())
                .filter(|index| {
                    !done[*index]
                        && (0..nodes.len())
                            .all(|from| done[from] || !edge_lists[from].contains(index))
                })
                .min_by_key(|index| ranks[*index])
                .expect("cycle-free reference graph");
            done[chosen] = true;
            result.push(nodes[chosen]);
        }
        result
    }

    fn reachable(edges: &[Vec<usize>], from: usize, to: usize) -> bool {
        let mut stack = vec![from];
        let mut seen = vec![false; edges.len()];
        while let Some(node) = stack.pop() {
            if node == to {
                return true;
            }
            if seen[node] {
                continue;
            }
            seen[node] = true;
            stack.extend(edges[node].iter().copied());
        }
        false
    }

    fn next(seed: &mut u32) -> u32 {
        *seed ^= *seed << 13;
        *seed ^= *seed >> 17;
        *seed ^= *seed << 5;
        *seed
    }
}
