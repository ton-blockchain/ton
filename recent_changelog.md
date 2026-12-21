## 2026.12 Update
1. Isolated validators and collators from connections from untrusted IPs.
2. Optimized block collation and validation.
3. Replaced ADNL with QUIC for all traffic (except DHT).
4. Removed old membership certificates for protected overlays. New members can now be added only through a vote in validator registry.
5. Enabled improved block compression.
6. Added a limit of 10 peers per IP address in the public overlay.
7. [Global version 19](./doc/GlobalVersions.md): optimized block format.
8. Various other changes and stability fixes.

Besides the work of the core team, this update also includes contributions from multiple bug-bounty hunters.
