# S07 isolated ingress qualification

Run date: 2026-12-02. Scope: a private, tailnet-only transport probe on CT 600.
This did not start or route traffic to the S07 service, authenticate a Discord
user, or enable the callback. The temporary upstream was a TLS echo process.
Its Linux x64 probe binary was 7,069,856 bytes, SHA-256
`7c70170cf90a0a38b180bb2aface68a4d9ea88082bfdc88f63adea506a08c758`.

## Result

**PASS — transport seam probe only.** Tailscale Serve 1.104.7 forwarded the
private path through the protected Unix socket to Caddy 2.11.7. The adapted
Caddy configuration had admin disabled, automatic HTTPS disabled, and one
listener: `unix//srv/motchi/s07-qa/probe/caddy.sock|0600`. The route accepted
only socket Host `localhost` with Tailscale-set `X-Forwarded-Host` equal to the
configured public origin and `X-Forwarded-Proto` equal to `https`. It restored
the fixed `/v2` prefix, set the exact upstream Host and TLS SNI, verified the
upstream against a temporary pinned QA CA, and removed forwarded headers before
the upstream request.

With client-supplied spoofed XFH, XFF, and XFP, the upstream observed:

```text
host: motchi.tail7bcb8c.ts.net
path: /v2/sessions/discord/callback
tls: true
remoteAddr: 127.0.0.1:<ephemeral port>
admissionSource: 127.0.0.1
forwardedHost / forwardedFor / forwardedProto: absent
```

A direct request to the Caddy socket with a bad forwarded host returned 404.
Tailscale's separate raw Unix-socket probe also showed that it rewrites socket
Host to `localhost`, removes the Serve mount prefix, preserves the query, and
overwrites client-supplied forwarding headers with its own values.

## Limits and cleanup

The probe validates routing, TLS, Host, and header handling, but it does not
exercise the actual S07 HTTP server. The service's `clientSource` uses only
`Request.RemoteAddr` and ignores forwarded headers. Therefore all callers
behind this loopback TLS proxy receive the same `127.0.0.1` source identity for
source quotas. Do not treat the proxy seam as Q08 admission qualification:
distinct-source isolation is **BLOCKED** pending an independently reviewed
source-identity design. Q09 service-plus-proxy composition remains
**NOT_RUN**. This probe does not justify trusting arbitrary forwarded values.

Both unique private Serve paths on port 8443 were removed with path-scoped
commands. The final `tailscale serve status --json` matched the saved baseline:
only the pre-existing 443 `/` route to `http://127.0.0.1:8080` remains, with
Funnel still enabled only on 443. The three temporary `motchi-s07-*probe`
systemd units are inactive. No public route, existing service, or global proxy
configuration was changed.
