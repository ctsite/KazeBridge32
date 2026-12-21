# Mitsubishi Electric Taiwan fixtures

These replies were written by hand from the fields the vendor's app reads,
in the reply envelope the cloud was seen to use for a refusal
(`{"Status": {"Success", "Code", "Message"}}`); none was captured from a
signed-in account. Every identifier is fake: the device ids, names, model
code and tokens. The message texts are placeholders.

- `login.json`: a reply to `POST UserAuth/Login`, in PascalCase.
- `login_camel.json`: the same in camelCase, which the bridge reads too.
- `refused.json`: an expired access token (code `40101`).
- `ac_list.json`: a reply to `GET UserDevice/GetAirConditionerDevices`; the
  third entry has no id.
- `other_list.json`: a reply to `GET UserDevice/GetVentilationDevices`.
- `ac.json`: a reply to `GET UserDevice/GetAirConditioner/<id>`, with every
  list.
- `ac_bare.json`: the same without lists, cooling at 25.5 °C.
