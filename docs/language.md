# The user's language

LeptOS keeps one language per user. This page is about the choice and
how programs read it; how they show their text in it, and how a program
is translated, is in `localization.md`.

## Choosing it

**Appearance** (the desktop icon, `/bin/appearance`) has a **Language**
box. It lists the installed languages by their own names (Deutsch,
English (UK), English (US), Français, Magyar). Saving a different one
writes the user's locale file. Programs started after that use it. The
ones already running (the desktop, the tray) keep the old language until
they start again, at the next login at the latest: a running program's
environment cannot be changed from outside, and the session's `LANG`
stays as it was until then.

The first start of an installed LeptOS asks for the language too, for the
account it makes (`install.md`).

## Installed languages

Each language is one file in `/usr/share/system/lang`, named by its locale
code: language and country, as in `LANG`.

| File | Shown as |
|---|---|
| `en_US.txt` | English (US): the default |
| `en_GB.txt` | English (UK) |
| `de_DE.txt` | Deutsch |
| `fr_FR.txt` | Français |
| `hu_HU.txt` | Magyar |

A file holds `key=value` lines. `#` starts a comment. Its `name=` line is
the language's name in that language, which is what the box shows:

```
# Hungarian.
name=Magyar
```

The same files hold the language's number, size and date formats
(`decimal=`, `date=`, `months=`, ...; see `localization.md`). A code is
letters, digits and `_` (at most 23); a file without `name=` is shown by
its code. Adding a language means adding a file in `src/lang/`, which the
build puts on the drive (`mk/assets.mk`).

## Where the choice is kept

`$LOCALAPPDATA/locale`, or `~/.config/locale`:

```
# The language (Appearance writes it; read at login).
LANG=hu_HU.UTF-8
```

**At login** the greeter reads it and sets the session's `LANG` to it.
Without the file the session gets `LANG=C`, as before. Programs started
from a Terminal inherit `LANG`. Apps started with applaunch (the desktop
icons, the App Manager) get `LANG` set to the choice as it is when they
start.

## Reading it in a program

`LANG` can be older than the choice (it was set at login), and a
program started some other way may have no environment at all. Ask the
helper instead. It returns the locale code, from the first of:
1. the user's locale file, which is the newest choice;
2. `LANG`;
3. `en_US`.

**Lua** (the `sys` module, version 1.1; 1.2 adds `sys.gettext`, the
translations):

```lua
local sys = require "sys"
local lang = sys.lang()          -- "hu_HU", "en_US", ...
if lang:sub(1, 2) == "hu" then ... end
```

A pack that uses it asks for `"sys": "1.1"` in its manifest.

**C** (`src/user/lib/userdir.h`, native and POSIX programs):

```c
char lang[LANG_CODE_MAX];
user_lang(appdata, lang_env, lang, sizeof lang);
```

Native programs pass `rat_getenv("LOCALAPPDATA")` and
`rat_getenv("LANG")`; POSIX ones pass the same names through `getenv`.
Either may be NULL.

The same header has:
- `lang_list()`, which calls a function for each installed language with
  its code and name;
- `lang_code_of()`, which turns `hu_HU.UTF-8` into `hu_HU`;
- `user_lang_save()`, which writes the locale file.

**Forms:** a `QComboBox` with the dynamic property `leptos` set to
`languages` lists the installed languages. formdlg fills it, and its
value is the chosen code.

To show text in the language, a program does not read the code itself:
gettext does (`localization.md`), and `intl_number`, `intl_date` and the
others write numbers and dates its way.

## Not yet

- **Real locales:** newlib is built with the "C" locale only.
  `setlocale(LC_ALL, "")` with `LANG=hu_HU.UTF-8` stays in "C": programs
  format with LeptOS's `intl_*` functions instead. Names sort the same way
  in every language, accents and capitals aside (`localization.md`,
  "Limits").
- **Fonts:** a language needing characters outside the bundled fonts would
  need fonts for them.
