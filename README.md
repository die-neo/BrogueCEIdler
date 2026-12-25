Brogue CE
=========

> *Countless adventurers before you have descended this torch-lit staircase,
> seeking the promised riches below. As you reach the bottom and step into
> the wide cavern, the doors behind you seal with a powerful magic...*
>
> ***Welcome to the Dungeons of Doom!***

*Brogue* is a single-player strategy game set in the halls of a mysterious
and randomly-generated dungeon. The objective is simple enough -- retrieve the
fabled Amulet of Yendor from the 26th level -- but the dungeon is riddled with
danger. Horrifying creatures and devious, trap-ridden terrain await. Yet it is
also riddled with weapons, potions, and artifacts of forgotten power. Survival
demands strength and cunning in equal measure as you descend, making the most
of what the dungeon gives you. You will make sacrifices, narrow escapes,
and maybe even some friends along the way -- but will you be one of the
lucky few to return alive?

- [Downloads](https://github.com/BrogueCE/BrogueCE/releases)
- [Wiki](https://brogue.wiki)
- [Forum (Reddit)](https://www.reddit.com/r/brogueforum/)
- [Roguelikes Discord](https://discord.gg/9pmFGKx) (we have a #brogue channel)
- IRC: [##brogue on Libera Chat](https://kiwiirc.com/nextclient/irc.libera.chat/##brogue)
- [Original website](https://sites.google.com/site/broguegame/)

Ports to other platforms:
- [Android port](https://github.com/bilgincoskun/brogue-android-port/releases)
- [iPad : iBrogueCE] https://apps.apple.com/us/app/ibroguece/id1619142059
- [iPad : Brogue SE] https://apps.apple.com/us/app/brogue/id613921309


Playing
-------

If you downloaded a [release][releases], you can open the game as follows:

### Windows

Run `brogue.exe`.

### Mac

Run the included app.

As it's an unsigned program, you may have to convince macOS to let you run it.

For newer MacOS versions, you will need to:
- Open the program to receive a warning dialog, click "Done"
- Open the Settings app and find the "Privacy & Security" tab
- Scroll to the bottom and look for "Brogue CE.app was blocked ..."
- Click "Open Anyway"
- When the app dialog appears again, choose "Open Anyway"

### Linux

Run the `./brogue` script in the same the folder as this file.

Make sure you have SDL2 and SDL2_image installed via your package manager. The
required packages are:

- Debian/Ubuntu: `libsdl2-2.0-0 libsdl2-image-2.0-0`
- Fedora: `SDL2 SDL2_image`
- Arch: `sdl2 sdl2_image`

You can also run `./make-link-for-desktop.sh` to generate a .desktop file to
place on your desktop or applications folder.

### More information

Graphical tiles are included; press 'G' to toggle them.

For some tips on playing the game, check out brogue.wiki. It has been written
from scratch by the community just for Brogue CE!

If you downloaded the source code, you will need to build the game first. For
instructions, see `BUILD.md`.

Brogue supports some command-line options; run `brogue --help` for more info.
(On Windows, if you want to see output in the command prompt, use
`brogue-cmd.bat`.)

### Idle mode

The game can play itself. Choose *Play > Idle Mode* from the main menu, press
`A` during a game, or run `brogue --idle [style] [--idle-speed 1-7]`.

| Style           | How it plays                                                |
|-----------------|-------------------------------------------------------------|
| Balanced        | Rests when hurt and uses whatever suits the fight           |
| Aggressive      | Charges everything in sight, rarely rests, never retreats   |
| Passive         | Avoids fights, retreats early and always rests to full      |
| Ranged          | Throws darts and javelins and keeps its distance            |
| Mage            | Staffs and wands first, then waits for them to recharge     |
| Assassin        | Hunts sleeping monsters and avoids groups that are awake    |
| Treasure Hunter | Clears and searches every level before moving on            |
| Speedrunner     | Heads for the stairs and fights only when blocked           |
| Gambler         | Tries every unknown potion, scroll and wand on the spot     |

While it plays:

- `+` / `-` change the speed, from 0.25x to 8x and then Max
- `s` switches to the next style
- `space` pauses and resumes
- `Esc`, a click or any other key stops it and hands you the controls

By default a new game starts a few seconds after each one ends; the idle mode
panel can turn that off. Games that end while the autopilot is playing are left
out of your high scores and run history. With automatic restarts on, each one
replaces `LastRecording.broguerec`.


Contributing
------------

Please see our [contribution guide][contrib] for all the ways you can help make
Brogue better!

[contrib]: https://github.com/tmewett/BrogueCE/wiki/Contribution-guide


About
-----

### What is Community Edition?

Brogue was created by Brian Walker. This version, *Brogue: Community Edition*,
is a continuation of its development. It has several main goals:

- fix bugs and crashes
- add useful quality of life and non-gameplay features
- improve the gameplay and keep it exciting
- ease development and maintenance
- be a convenient base for forks and ports to new platforms

### How is CE different from the original Brogue?

Please refer to the changelog or release history for a complete list. There is
also a wiki page: [Changes from original][cfo].

[cfo]: https://github.com/tmewett/BrogueCE/wiki/Changes-from-original

### How is the project run, and how are changes decided?

The project is run with a "benevolent dictator" model, with myself (tmewett) in
charge. There are many other testers and regular contributors; see the
contribution guide to get involved!

We always try to make changes in the same spirit as the rest of the game. Anyone
can propose a change - all discussion occurs in our GitHub issue tracker or on
our development Discord (see contributing guide). We also make sure that things are
well play-tested.


[releases]: https://github.com/tmewett/BrogueCE/releases
