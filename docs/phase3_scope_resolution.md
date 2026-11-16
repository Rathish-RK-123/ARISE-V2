# Phase 3 scope resolution

## Decision

ROS 2/DDS is **deferred**. It is not an authoritative Phase 3 requirement,
and no ROS 2 subsystem will be added in this phase.

Phase 3 includes the already-implemented generic Runtime API from Appendix C,
plus the Linux resource-enforcement work explicitly required by the current
Phase 3 directive: cgroup-v2 enforcement, real multi-workload arbitration,
ActionExecutor integration, truthful observability, and AArch64 deployment
readiness. Physical hardware execution remains a required validation activity,
not a claim that cross-compilation can satisfy.

## Evidence

`arise_spec.txt` and `ARISE_v4_Reconstructed_Specification.pdf` are the
reconstructed specification. Their Appendix C defines `arise::Runtime` and
its lifecycle/status API, with no `rclcpp`, ROS 2 node, DDS middleware, or
robotics runtime requirement. ROS 2/DDS appears in the specification only as
an example of a communication-layer QoS mechanism distinct from ARISE's
inference runtime QoS contract.

`docs/phase3_acceptance.md` correctly scopes the completed Runtime facade to
Appendix C. `docs/phase3_forensic_audit.md` identifies the conflict: the
handoff roadmap additionally lists ROS 2, but records that the authoritative
Phase 3 acceptance scope excludes it. The handoff report is therefore useful
roadmap context, not authority to expand this phase beyond the specification.

The existing generic robotics C-ABI workload remains intact. Its declared
`ros2_integration=not_implemented` status remains truthful; it must not be
replaced by synthetic ROS types or an untested dependency.
