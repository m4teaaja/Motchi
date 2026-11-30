# Pipe V2 goldens

`frames.json` pins exact wire and payload bytes as lowercase hex. Direction names the sender. Positive vectors carry header fields used independently to encode for the peer. Negative vectors pin the first stable decoder failure. Header-only mixed-major vectors declare an unread payload, so a decoder that reads past the header cannot pass. `sessions.json` pins lifecycle traces with ordered controller, provider, clock and local-host observations. These are test-only; platform custody and Runtime V1 readiness are modeled observations. The clock vectors in clock.json cover earliest signed expiry, conservative conversion, delay, rollback and overflow.

The native consumer reads the same positive provider frames as a sequenced binary stream in consumer-session.bin and verifies header-only major rejection with consumer-mixed-major.bin.
