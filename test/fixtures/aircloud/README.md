# Hitachi airCloud Go fixtures

These replies were written by hand after the shapes other clients have
published (see `docs/aircloud-protocols.md`); nothing in them was captured.
Every identifier is fake: the ids, names, model codes, addresses and tokens.
The tokens are JWTs without a real signature.

- `login.json`: a reply to `POST /iam/auth/sign-in`. The access token runs
  for 14 days, the refresh token for 90.
- `renewed.json`: a reply to `POST /iam/auth/refresh-token` a week later,
  which leaves out the refresh token's lifetime.
- `families.json`: a reply to `GET /iam/family-account/v2/groups`, with one
  family named twice.
- `units.json`: a reply to `GET /rac/ownership/groups/<family>/idu-list`:
  a unit heating, one switched off in automatic mode (offline, with a
  fault, no room temperature and the "no humidity" number), and one with
  only the fields a unit can't do without.
- `units_push.json`: units with the push channel's field names, inside
  `result`: a room air conditioner, then the types the bridge lists as
  unsupported, by type and by their fields, and one without a hardware id.
- `caps.json`: a reply to `POST /rac/model-wise/rac-configuration`:
  a cooling-only unit whose dry, fan and automatic modes have no
  temperature, one with everything and an offset in automatic mode, one
  with values that make no sense, and one without modes.
