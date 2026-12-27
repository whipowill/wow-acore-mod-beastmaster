# Beastmaster for AzerothCore

An AzerothCore module adding extra beast management solutions for Hunters.

- **Rename a pet at any time**, as often as you like.
- **Open the stable from anywhere**, in the game's own stable window.
- **A virtual stable** for as many pets as you like.
- **Pets that level with you**, so a new pet is useful right away.
- **Pets that never go hungry** (optional, off by default).

## Commands

| Command | |
|---|---|
| `.beastmaster rename` | Clears the name of the pet that is out. It is called by its family again (Wolf, Cat, ...), and you can name it with the game's own Rename option (right-click its portrait). |
| `.beastmaster stable` | Opens the game's own stable window, to store, take out and swap pets and to buy slots. It closes after two minutes, or when a fight starts. |
| `.beastmaster store` | Puts your current (or dismissed) pet in the virtual stable, which has no limit. Without a pet it shows the list. |
| `.beastmaster list` | Lists the pets in both stables, numbered. |
| `.beastmaster call 2` or `.beastmaster call Rex` | Takes that pet out, from either stable. Your current pet, if you have one, takes its place. |

`stable`, `store` and `call` do not work while mounted, dead, in combat or in a battleground or arena.

## Install

Put the folder in `modules/`, re-run CMake and rebuild. There is no SQL to import and no client patch.

## Settings

Copy `conf/Beastmaster.conf.dist` to `Beastmaster.conf` and edit it.

| Option | Default | |
|---|---|---|
| `Beastmaster.Rename` | `1` | The command `.beastmaster rename`. |
| `Beastmaster.Stable` | `1` | The commands `.beastmaster stable`, `store`, `list` and `call`. |
| `Beastmaster.VirtualStable` | `1` | The virtual stable. With `0` the command `store` is off and only the normal stable is left. |
| `Beastmaster.TownOnly` | `0` | `1` allows `stable`, `store` and `call` only in a town: in a city, in an inn, or within 100 yards of a friendly innkeeper or stable master. For both kinds of stable; `list` works anywhere. |
| `Beastmaster.AutoLevel` | `2` | `2` keeps pets at the hunter's level, `1` raises a pet once, right after taming, `0` is off. |
| `Beastmaster.AlwaysFed` | `0` | `1` keeps pets happy at all times, so they never need food. |

## How it works

- `list` and `call` always cover both stables, so switching the virtual one off leaves no pet behind. The stable window shows only the pets in the normal one.
- The virtual stable uses the core's own table `character_pet`: the `owner` of a pet put away is the character's guid plus 2147483648, so the core leaves it alone. Pets keep their name, level, talents and spells.
- Take your pets out of the virtual stable before you remove the module. They stay in the database, but only the module can bring them back.
- Keep `CharacterDatabase.WorkerThreads = 1` (the default).
- Pets are never lowered by this module. Pets in a stable are raised when they are taken out.

## License

[GNU Affero General Public License v3.0](LICENSE)

## External Links

- [AzerothCore](https://github.com/azerothcore/azerothcore-wotlk)
- [AzerothCore module guide](https://www.azerothcore.org/wiki/create-a-module)
