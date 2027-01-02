# Compatibility

The TVs Home+ has been tried on, from reports by the people who tried them. A report that something doesn't work is as useful as one that does.

**Tried it on a TV that isn't here, or a different firmware?** [Send a compatibility report](https://github.com/pbalazaar/home-plus/issues/new?template=compatibility.yml) (on the TV, **Settings → About → Compatibility Report** shows a QR code for the form). It takes a few minutes, and it's added to this list with your name.

| TV | webOS (firmware) | Home+ | Works | Doesn't work, or not tried | Report |
|---|---|---|---|---|---|
| LG OLED C3 | 9.2.1 (23.20.59) | Development TV (tested through 0.28.0); see individual PRs for validation | Launcher, Control Center (in Home+ and over other apps), two-pane Settings, Top Shelf and languages | This is not a formal acceptance report for every feature or release | Home+'s author; development notes in `CLAUDE.md` |
| LG QNED80ACA | webOS 25 / 10.3.1 | 0.23 | Setup, apps and HDMI, Home button including restart, remote, Control Center, Stremio Continue Watching, standby and wake reported working | Returning to LG Home / disabling takeover reported not working; hook setup not reported and cause unconfirmed | [idk123guy5-arch](https://github.com/idk123guy5-arch), [#62](https://github.com/pbalazaar/home-plus/issues/62) |
| LG OLED C1 | 6.5.3 (03.53.54) | 0.21.0 (0.20.0 couldn't finish setup on webOS 6's Node 8) | Setup and elevation, the boot script, Continue Watching from Jellyfin | Without LG Input Hook: the Control Center over other apps and the Home button not tried; Stremio, Trakt, Plex and TMDB not reported | [mattokar](https://github.com/mattokar), [#37](https://github.com/pbalazaar/home-plus/issues/37) |
| LG OLED C4 (OLED65C4PSA) | 26, build 11.2.0-3703 (43.21.73) | 0.22.0, with [#43](https://github.com/pbalazaar/home-plus/pull/43)'s Trakt sign-in (without it, 0.22.0 couldn't sign in with a new Trakt Development app) | Setup, with the service still running after a TV restart; the Home button opening Home+ (LG's home screen shows for a moment first); Continue Watching from Stremio and Trakt (Trakt refreshed its token and stayed signed in after a restart) | No Flash isn't offered (LG's home screen is a Flutter app on webOS 26); without LG Input Hook, not tried: opening apps and HDMI inputs from Home+, the Control Center, standby and wake, giving the Home button back to LG | [MoBluey](https://github.com/MoBluey), [#44](https://github.com/pbalazaar/home-plus/issues/44) |
| LG 75UN9070AUD | 5.6.2 (04.64.00) | 0.36.0 | Setup, opening apps and HDMI inputs, the Home button including after a TV restart, the remote's arrows, OK, Back and pointer, Continue Watching from Jellyfin, returning to LG Home / disabling takeover | Not tried: the Control Center, standby and wake; whether LG Input Hook was installed wasn't said | [Jukelyn](https://github.com/Jukelyn), [#174](https://github.com/pbalazaar/home-plus/issues/174) |
| LG UM7400PLB | 4.10 (05.40.97) | 0.32.0, with [#145](https://github.com/pbalazaar/home-plus/pull/145)'s sound fix (without it, 0.32.0 crashed at the first key press) | Getting past setup, the sounds and the Home button; "works perfectly", in the owner's words | Changing what a button opens (on webOS 4 the Settings and Input buttons [stay LG's](#webos-4)). The remote isn't a Magic Remote; which other features were tried wasn't said | [krankerwager](https://github.com/krankerwager), [#136](https://github.com/pbalazaar/home-plus/issues/136) |

**How to read it:** "webOS" and "firmware" are as **Settings → General → About This TV** shows them. "Works" lists what the reporter tried. Up to Home+ 0.22.0, the Control Center over other apps and a Home button without a flash need [LG Input Hook](https://github.com/Simon34545/lginputhook) on every TV; from 0.23.0, Home+ does both itself where LG's key handling lets it (it does on the C3). So a report says which Home+ it tried, and whether LG Input Hook was installed.

## webOS 26

webOS 26 (release 11) has another window system than the webOS before it, which can't show Home+'s Control Center over other apps as it does elsewhere. There:

- the Settings and Input buttons can be Home+'s only with [LG Input Hook](https://github.com/Simon34545/lginputhook). They then open its Control Center and its inputs, in Home+ and over other apps;
- over another app the Control Center is a page in a window of its own, a small hidden app (`com.github.pbalazaar.homeplus.panel`) that Home+ installs on these TVs alone, once one of the two buttons is its own. Until that's there, or if it doesn't show, the buttons open LG's Quick Settings and Input picker. Its glass is a plain tint, and Settings, Recents and editing open in Home+. It works on the 43NU8E, where it takes 2 to 4 s to open, and took 7 to 8 s the first time after the TV starts. **Remove Home+** takes it away too; removing Home+ from the Homebrew Channel leaves it, and it does nothing by itself;
- **No Flash** isn't offered where it would need Home+'s own key handling.

Apart from that window, this comes from two owners' tests, on an LG G3 (11.2.0-3713) and an LG 43NU8E (11.2.0-3224), in [#104](https://github.com/pbalazaar/home-plus/issues/104).

## webOS 4

That's 2018 TVs (webOS 4.0) and 2019 ones (webOS 4.5). Until 0.32.0, when Home+'s service became a program of its own, it needed a newer Node than theirs. Each build is now checked against LG's firmware for both (4.4.2 and 4.10.0): the libraries and functions Home+'s programs use are all there, which isn't to say that everything works. **One webOS 4 TV is known to run it**, an LG UM7400PLB from 2019. 0.32.0 crashed there at the first key press, in LG's own sound driver, so on webOS 4 the sounds now go through PulseAudio ([#136](https://github.com/pbalazaar/home-plus/issues/136)). [Your report](https://github.com/pbalazaar/home-plus/issues/new?template=compatibility.yml) would help, above all from a 2018 TV. [A port of 0.29.0](https://github.com/pablo7798/home-plus-webos4), with a service of its own, has run on an LG 50UK6950PLB (webOS 4.4.3, firmware 05.50.70): the launcher, the Home button, and coming back to Home+ after an app closes all worked.

webOS 4 lacks what these need, so Home+ leaves them out there:

- **the Control Center over other apps.** It opens in Home+ only (up to the clock, then **OK**), and the Settings and Input buttons stay LG's, with or without LG Input Hook;
- **the Sleep Timer**, which the Control Center shows as Not Available;
- **Default Home App.** Without it, **Open Home+ at Startup** works when the TV starts, not when it wakes from standby;
- **apps' own recommendations** in Top Shelf (what's popular, from TMDB, is shown instead if you added its key);
- **Blur Over Video.**

On webOS 4.0, LG's home screen is a part of the system rather than an app. The Home button opens Home+ without it showing first, so Settings has no **No Flash** choice.
