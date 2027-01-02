# Known issues

## Old 3DS performance

Most [Super FX and SA-1](https://en.wikipedia.org/wiki/List_of_Super_NES_enhancement_chips#List_of_Super_NES_games_with_enhancement_chips) titles are too demanding for full speed.
They are only listed below when there is another issue or a relevant New 3DS note.

Games with heavy in-frame palette changes can also struggle, typically racing games with scrolling road effects and/or gradient skies.

## In-frame palette changes

Set `In-Frame Palette Changes` to `Enabled` for the most accurate visuals.
Disabling it improves performance, but some games will show visible glitches. New 3DS uses `Enabled` by default.<br>
For per-game tuning, see the [performance tips](README.md#game-performance).<br>
The examples below cover only some affected games.

* Top Gear 1 & 2 - bugged road textures (representative of several racers using the per-scanline road palette effect)
* Super Turrican - missing background gradients (representative of several games using HDMA sky/background gradients)
* Mortal Kombat II - glitched small character portraits
* Timon & Pumbaa's Jungle Games - GFX glitches on the menu and during gameplay


## Flickering horizontal line
A few games may show a thin flickering horizontal line, caused by small timing differences. They are fully playable and not listed below.

## Audio accuracy
This core is based on **snes9x 1.43**, which uses the older, less accurate SNES APU rather than Blargg's APU, so a few games have inaccurate or glitchy audio.

## Game-specific issues

The tables are based on the [Snes9x for 3DS Compatibility List](http://wiki.gbatemp.net/wiki/Snes9x_for_3DS), narrowed to titles flagged with problems (entries reported as running fine were removed). The original list is partly outdated and not all entries have been re-verified for this fork.

Issues can have different causes, including emulator bugs and missing broadcast or CD-era services. Games that need an unsupported SNES accessory are [listed separately](#games-requiring-unsupported-accessories).

Regions and statuses come from the original list. The notes have been reworded and shortened, with updates where behavior has since changed. Regional duplicates are merged into a single row where the issue is the same.

Testing notes refer to Old 3DS and New 3DS. "Old 3DS" also covers the original 2DS and "New 3DS" covers the New 2DS XL.

Some entries originally reported as "flicker" were also dropped, where the cause is the 3DS display's motion blur - pixel art can smear while the image scrolls (e.g. Super Mario World, also visible on Virtual Console), not an emulation issue. Scaling the picture up (e.g. 4:3 Fit) with the Smooth scale filter makes it less noticeable.

Status follows the original list's definitions:

🟡&nbsp;**Issues** - games that mostly work but with more serious yet playable bugs<br>
🔴&nbsp;**Broken** - games that do not load and have major problems and/or are unplayable, or have consistent lockups.

| Game | Region | Status | Notes |
| --- | --- | --- | --- |
| Doom | 🇪🇺 🇯🇵 🇺🇸 | 🟡&nbsp;Issues | N3DS: full speed. Loading a savestate shows broken tiles flashing white. |
| Dragon Ball Z - La Legende Saien | 🇪🇺 | 🟡&nbsp;Issues | O3DS: Battles run full speed with heavy flickering and some glitches, good audio. Playable. N3DS: full speed, good audio, very playable. |
| Emit Vol. 1 - Toki no Maigo | 🇯🇵 | 🟡&nbsp;Issues | O3DS & N3DS: Full speed but no audio (audio CD required). Playable. |
| Emit Vol. 2 - Inochigake no Tabi | 🇯🇵 | 🟡&nbsp;Issues | O3DS & N3DS: Full speed but no audio (audio CD required). Playable. |
| Emit Vol. 3 - Watashi ni Sayonara o | 🇯🇵 | 🟡&nbsp;Issues | O3DS & N3DS: Full speed but no audio (audio CD required). Playable. |
| ESPN Sunday Night NFL | 🇺🇸 | 🟡&nbsp;Issues | O3DS & N3DS: The field sometimes flashes white, and the yard lines are missing. |
| Hayazashi Nidan Morita Shougi | 🇯🇵 | 🔴&nbsp;Broken | O3DS & N3DS: Starts, but the opponent never plays and the player wins after the first move. Needs the ST011 chip, which is only partly emulated. |
| Hayazashi Nidan Morita Shougi 2 | 🇯🇵 | 🔴&nbsp;Broken | O3DS & N3DS: Freezes after starting a game. Needs the ST018 chip, which is not emulated. |
| Mecarobot Golf | 🇺🇸 | 🟡&nbsp;Issues | O3DS & N3DS: Heavy flickering on the golf course. |
| Momotarou Dentetsu Happy | 🇯🇵 | 🟡&nbsp;Issues | Uses the SPC7110 chip. First start shows a chip self-test: press the requested button and reset, twice. O3DS: ~36-59 FPS without frameskip, good audio, playable. N3DS: full speed, good audio, very playable. |
| Super Power League 4 | 🇯🇵 | 🟡&nbsp;Issues | Uses the SPC7110 chip. First start shows a chip self-test: press the requested button and reset, twice. O3DS: ~44-59 FPS without frameskip, good audio, playable. N3DS: full speed, good audio, very playable. |
| Tengai Makyou Zero | 🇯🇵 | 🟡&nbsp;Issues | Uses the SPC7110 chip. First start shows a chip self-test: press the requested button and reset, twice. O3DS: ~50-59 FPS without frameskip, good audio, playable. N3DS: full speed, good audio, very playable. |
| Williams Arcade's Greatest Hits | 🇪🇺 🇺🇸 | 🟡&nbsp;Issues | O3DS & N3DS: All games run at full speed but with no SFX. Playable. |

### Games requiring unsupported accessories

These games need a SNES accessory that this emulator does not support, so they are not playable.

| Game | Region | Requires |
| --- | --- | --- |
| Battle Clash | 🇪🇺 🇺🇸 | Super Scope |
| Bazooka Blitzkrieg | 🇺🇸 | Super Scope |
| Exertainment Life Fitness Mega Cart | 🇪🇺 | Life Fitness exercise bike |
| Get in the Hole | 🇯🇵 | Golf club and sensor mat |
| MACS Basic Rifle Marksmanship | 🇺🇸 | M.A.C.S. light rifle |
| Mario Paint | 🇪🇺 🇺🇸 | SNES Mouse (joypad patch available) |
| Mario to Wario | 🇯🇵 | SNES Mouse (joypad patch available) |
| Metal Combat - Falcon's Revenge | 🇪🇺 🇺🇸 | Super Scope |
| Miracle Piano Teaching System, The | 🇺🇸 | Miracle piano keyboard |
| X Zone | 🇪🇺 🇺🇸 | Super Scope |
| Yoshi's Safari / Yoshi no Road Hunting | 🇪🇺 🇯🇵 🇺🇸 | Super Scope |

### Satellaview (BS-X) games

Place the BIOS file at `/3ds/snes9x_3ds/BS-X.bin` with that exact filename and casing. Some titles require it.
There are SoundLink games whose music was streamed live, so offline that audio is gone.
Several titles also hang on broadcast "wait" or "time-check" screens.
Some can be skipped via _fast forward_ or a community patch, others can't get past them at all.

The table below lists problematic games on this emulator.
For general Satellaview background - including compatibility categories and available patches - see this [community games list](https://forums.launchbox-app.com/topic/90630-nintendo-satellaview-organised-functional-games-list-no-more-guessing/).

| Game | Region | Status | Notes |
| --- | --- | --- | --- |
| BS Dragon Quest | 🇯🇵 | 🔴&nbsp;Broken | O3DS & N3DS: Crashes after the main menu. |
| BS F-Zero Grand Prix - Dai-1-shuu to Dai-4-shuu (Knight/Queen/King/Ace League) | 🇯🇵 | 🟡&nbsp;Issues | O3DS & N3DS: SoundLink game with forced timed wait screens. Skip via fast forward (slow) or a community patch (e.g. romhacking.net). Corrupted colours on some tracks. |
| BS Fire Emblem - Akaneia Senki Hen - Dai-1-wa to Dai-4-wa | 🇯🇵 | 🔴&nbsp;Broken | O3DS & N3DS: Black screen (Dai-1: red screen). |
| BS Kodomo Chousadan Mighty Pockets Chousa 3 - Kyakusen Queen Patra no Nazo | 🇯🇵 | 🔴&nbsp;Broken | O3DS & N3DS: Black screen. |
| BS Koubo Kenshou Magazine | 🇯🇵 | 🔴&nbsp;Broken | O3DS & N3DS: Black screen. |
| BS Marvelous Time Athletic Course - Dai-1 to Dai-4 | 🇯🇵 | 🔴&nbsp;Broken | O3DS & N3DS: Freezes after boot. |
| BS Parlor! Parlor! - Dai-2-shuu | 🇯🇵 | 🔴&nbsp;Broken | O3DS & N3DS: Freezes after the title screen. |
| BS Shin Onigashima - Dai-1-wa to Dai-4-wa | 🇯🇵 | 🔴&nbsp;Broken | O3DS & N3DS: Freezes after the title screen. |
| BS Super Mario Collection - Dai-3-shuu | 🇯🇵 | 🟡&nbsp;Issues | O3DS & N3DS: Full speed. No music, SFX only. Playable. |
| BS Super Mario USA - Power Challenge - Dai-1-kai to Dai-4-kai | 🇯🇵 | 🟡&nbsp;Issues | O3DS & N3DS: Full speed. No music, SFX only. Playable. |
| BS Tantei Club - Yuki ni Kieta Kako - Zenpen/Chuuhen/Kouhen | 🇯🇵 | 🔴&nbsp;Broken | O3DS & N3DS: Black screen. |
| BS Waiwai Check 3-7 | 🇯🇵 | 🔴&nbsp;Broken | O3DS & N3DS: Glitched. |
| BS Zelda no Densetsu - Dai-3-wa | 🇯🇵 | 🔴&nbsp;Broken | O3DS & N3DS: Black screen. |
| BS Zelda no Densetsu - Inishie no Sekiban - Dai-1-wa to Dai-4-wa | 🇯🇵 | 🔴&nbsp;Broken | O3DS & N3DS: Stuck early on. |
| Cu-On-Pa BS Ban | 🇯🇵 | 🔴&nbsp;Broken | O3DS & N3DS: Crashes in the menu. |
| Excitebike - Bunbun Mario Battle - Stadium 1 to 4 | 🇯🇵 | 🟡&nbsp;Issues | O3DS & N3DS: SoundLink game with forced timed wait screens. Skip via fast forward (slow) or a community patch (d4s). Playable. |
| Fenek - 6 Gatsugou | 🇯🇵 | 🔴&nbsp;Broken | O3DS & N3DS: Black screen. |
| Game Tora no Taikoban - 5-17 Gou / 5-31 Gou | 🇯🇵 | 🔴&nbsp;Broken | O3DS & N3DS: Black screen. |
| GoodsPress - 6 Gatsugou | 🇯🇵 | 🔴&nbsp;Broken | O3DS & N3DS: Black screen. |
| Nintendo Power Magazine 107 | 🇯🇵 | 🔴&nbsp;Broken | O3DS & N3DS: Black screen. |
| Satella Walker 2 - Sate Bou o Sukuidase! | 🇯🇵 | 🔴&nbsp;Broken | O3DS & N3DS: Black screen. |
| Spriggan Powered BS | 🇯🇵 | 🟡&nbsp;Issues | O3DS & N3DS: Full speed. No music, SFX only. Playable. |
| Super Mahjong Taikai | 🇯🇵 | 🟡&nbsp;Issues | O3DS & N3DS: Glitches on the KOEI logo. Full speed, good audio. Playable. |
| Sutte Hakkun (Event Version, 98 Fuyu Event Version, BS Version 2) | 🇯🇵 | 🔴&nbsp;Broken | Boots, but the game always believes a save exists: a file can be selected and the map loads, but no level can be chosen. Returning to the file-select menu leaves the cursor misplaced, and deleting the save files (and the .srm) repeats the same loop. |
