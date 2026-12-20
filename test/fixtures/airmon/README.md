# AIRMON fixtures

These replies were written by hand from the fields the vendor's app reads
and writes; none was captured from the real cloud. Every identifier is
fake: the ids, MACs, email address, tokens and model name. The tokens are
JWTs with made-up claims and a dummy signature.

- `auth.json`: a reply to `POST /v1/users/auth`. Its access token lists
  two units in `acl.all`.
- `jwts.json`: more tokens: `acl.all` as one text, no ACL, and broken ones.
- `profile.json`: a reply to `GET /v1/users`.
- `devices.json`: a reply to `GET /v1/devices`; the third entry has no MAC.
- `full.json`: a reply to `GET /v1/devices/mac/<mac>`.
- `push_wrapped.json`, `push_flat.json`: the two forms of a message on
  `devices/<mac>/status/json`; `push_other.json` is neither.
