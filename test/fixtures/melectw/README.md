# Mitsubishi Electric Taiwan fixtures

These replies were written by hand from the fields the vendor's app reads,
in the reply envelope the cloud was seen to use (`{"Status": {"Success",
"Code", "Message"}}`); the bridge logged only the shape of real replies, so
none holds a captured value but the codes. Every identifier is fake: the device ids, names, model
code and tokens. The message texts are placeholders.

- `login.json`: a reply to `POST UserAuth/Login`, in PascalCase, code `200`
  as seen, for an account in no family.
- `login_camel.json`: the same in camelCase, which the bridge reads too.
- `refused.json`: an expired access token (code `40101`).
- `no_family.json`: a device list refused with code `40301` (with HTTP 403),
  as for an account in no family.
- `ac_list.json`: a reply to `GET UserDevice/GetAirConditionerDevices`; the
  third entry has no id.
- `other_list.json`: a reply to `GET UserDevice/GetVentilationDevices`.
- `ac.json`: a reply to `GET UserDevice/GetAirConditioner/<id>`, with every
  list.
- `ac_bare.json`: the same without lists, cooling at 25.5 °C.
