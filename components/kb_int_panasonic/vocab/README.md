# Panasonic vocabulary

`vocab.json` holds the words Panasonic command lists use for what a command or a value is. The firmware reads a command's meaning from its name first and from its code second ([docs/panasonic-protocols.md](../../../docs/panasonic-protocols.md#command-list-profiles)). These words are the only place vendor wording lives: firmware sources hold none, and `tools/i18n.py check` fails if they do.

The build turns the file into a C table (`pn_vocab.h`, in the build directory) with `vocab.py`. The firmware build and the host tests both run it.

## Format

```json
{
  "commands": { "fan_speed": {"contains": ["風量", "風速"]}, … },
  "values":   { "off": {"contains": ["關", "停"], "exact": ["off"]}, … },
  "speeds":   { "靜音": 10, "標準": 50, "強": 80, … }
}
```

- **`commands`**: roles a command's name can have (`CommandName`), such as `fan_speed`, `mode`, `temperature`, `indoor`, `outdoor`, `timer` (also matched against `ParameterUnit`), `oscillation`, `vertical`, `horizontal`, `nanoe`, `pm25` and `pm25_level`.
- **`values`**: roles an enum value's name can have: `auto`, `swinging`, `off` and `on`.
- **`contains`** words match anywhere in a name, and **`exact`** words only the whole name. ASCII letters match in any case.
- **`speeds`**: whole value names of fan speeds, ranked from slow (1) to fast (255). A speed enum is ordered by these ranks when every manual value has one. A plain number ranks as itself.

The role names are fixed by the code (`PN_W_*` in `src/pn_proto.h`). A role the code doesn't know fails the build.

## Languages

There is no language setting and no block per language. Each role lists its words in every language and script seen, side by side, and a name either holds one of them or it doesn't. The names come from the vendor's cloud, which answers in its region's language whatever the phone's language is. A wording or language not listed here doesn't break anything: the list matches no word, its codes decide, the profile records it (`codes`), and the bridge logs:

    Panasonic: the command names of model <ModelType> match no known word, so its codes decide

To support that wording:

1. Add its words to the roles here.
2. Run `python3 components/kb_int_panasonic/vocab/vocab.py components/kb_int_panasonic/vocab/vocab.json --check`.
3. Run `make -C test/host test_panasonic`.

No code changes. The host tests prove this: they build a second table with words added through `vocab.py --add`, and check that the same list then resolves by its names.

Keep words specific. A short word in `contains` matches more names than intended. That matters most for single characters (`外`, `時`), which are only looked for where the code already expects them, such as readings at `0x04`/`0x05` or a range at `0x02`. A word can't be listed for two roles of the same section.
