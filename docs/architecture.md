# Architecture foundation

ARISE is organized around explicit boundaries: public interfaces live in `include/arise`, executable composition belongs in `src`, and verification belongs in `tests`. The initial foundation does not prescribe inference, persistence, scheduling, or networking behavior.

The daemon is packaged as `arised` and supervised by systemd. The unit applies a conservative privilege and filesystem profile while reserving systemd-managed state and log directories for future operational components.

Target code should keep resource ownership local and deterministic, make synchronization ownership explicit, depend on abstractions rather than concrete integrations, and expose minimal public APIs.
