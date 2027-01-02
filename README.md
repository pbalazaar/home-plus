# Home+

**A home screen replacement for rooted LG webOS TVs**, with Continue Watching from Plex, Jellyfin, Emby and Stremio, a profile for everyone in the family, and no ads.

<p align="center">
  <img src="docs/screenshots/homeplus-demo.gif" alt="Home+ asks Who's Watching?, then shows the home screens of three people, each with their own titles, wallpaper and app tiles, with the Control Center and the switch between profiles" width="800" height="450">
</p>

*Home+ drew this demo on a computer, from a real LG C3's apps, icons and titles. The people in it are made up.*

<details>
<summary><b>Watch the longer tour in full HD</b> (38 seconds)</summary>

https://github.com/user-attachments/assets/b7514626-b8fb-4b74-9152-2544ebb529c2

</details>

[![Latest release](https://img.shields.io/github/v/release/pbalazaar/home-plus)](https://github.com/pbalazaar/home-plus/releases/latest)
[![CI](https://img.shields.io/github/actions/workflow/status/pbalazaar/home-plus/ci.yml?branch=main&label=CI)](https://github.com/pbalazaar/home-plus/actions/workflows/ci.yml)
[![License: MIT](https://img.shields.io/github/license/pbalazaar/home-plus)](LICENSE)
[![Downloads](https://img.shields.io/github/downloads/pbalazaar/home-plus/total)](https://github.com/pbalazaar/home-plus/releases)
[![Platform: rooted LG webOS TVs](https://img.shields.io/badge/platform-rooted%20LG%20webOS%20TVs-blue)](#requirements)

Set as your home screen, it's there after the TV starts, the Home button goes to it, and closing an app comes back to it. Its Control Center handles the settings you change every day. tvOS-style, in a Liquid Glass look. Free and open source.

> **Can I use it?**
> - Your LG TV is **rooted** and has the [Homebrew Channel](https://github.com/webosbrew/webos-homebrew-channel). Most current LG firmware can't be rooted; the Homebrew Channel's page explains how to check yours.
> - It's **tested on an LG C3** with webOS 9.2.1 (firmware 23.20.59), and people have tried it on an **LG C1** (webOS 6), an **LG C4** (webOS 26), an **LG QNED80** (webOS 25), an **LG UN9070** (webOS 5.6) and an **LG UM7400** (webOS 4.10). Other models and webOS versions haven't been tried yet: [COMPATIBILITY.md](COMPATIBILITY.md) has the reports, and one from your TV adds to it.
> - On the C3, the remote's Home, Settings and Input buttons need no extra app: Home+ adds a key filter of its own to LG's key handling, so the Home button opens Home+ without LG's home screen showing first, and the Settings button can open Home+'s Control Center over any app. On TVs where that isn't possible, the optional [LG Input Hook](https://github.com/Simon34545/lginputhook) app does it. With [Home Chooser](#with-home-chooser) installed, the Home button is Home Chooser's, and on webOS 6 to 9 the Settings and Input buttons need LG Input Hook.

**Install:** on the TV, open the **Homebrew Channel**, choose **Home+** in its list and press **Install**, then open **Home+**. Changed your mind? **Settings → About → Remove Home+** removes its setup and uninstalls it. More in [Install](#install).

<p align="center">
  <img src="docs/banner.jpg" alt="Home+ on an LG TV: Prime Video's recommendations with Full Top Shelf Details over the dock's apps as clear glass tiles" width="100%">
</p>

*Home+ drew these screenshots on a computer, from a real LG C3's apps, icons and titles, some arranged or saved earlier for the picture. The people in the profiles are made up, with their wallpapers and what they're partway through, and so are the YouTube video and the devices on the TV's inputs. The Control Center over video shows the overlay over a still frame.*

> **Not affiliated with LG, Apple, Google, Stremio, Trakt, Jellyfin, Plex, Emby, Immich or TMDB.** Home+ uses the TMDB API but is not endorsed or certified by TMDB. Home+ is an independent project. tvOS and Liquid Glass are Apple's names for Apple's designs; Home+ only borrows the look. It runs on **rooted** TVs and uses Stremio's, Trakt's and Plex's web APIs unofficially. Use it at your own risk.

## What it does

- **Top Shelf:** focus an app in the top row and the screen fills with its pictures, one title at a time, like tvOS. Stremio, Jellyfin, Plex and Emby show what you're partway through; streaming apps show what's popular on them (with a free TMDB key), and YouTube new videos from your subscriptions; other apps get a glow taken from their icon, or [a picture of your own](#wallpaper) (or an Immich album's photos, one after another), which is also behind your apps below the top row.
- **Liquid Glass:** the dock, clock, buttons and menus bend the light at their edges and blur only what sits behind text. Focused tiles lift, sway and catch a moving light. The Magic Remote pointer steers that light.
- **App tiles:** like iOS 26's, every app can show its own colours, sit on a dark tile, or turn to glass: clear, or tinted in one of ten colours.
- **Motion and sound:** everything moves on springs, and menus grow out of the button that opened them. A soft click plays when focus moves, played the way tvOS plays its own: deeper on bigger items, softer when you move fast, and from where the focus is, in stereo. **Settings → General → Sounds** turns it off.
- **Continue Watching:** what you're partway through in Stremio (with your Trakt progress), Jellyfin, Plex or Emby, newest first. It turns to the next title every 10 seconds (or stays still: **Settings → Display & OLED → Top Shelf**); press **Up**, then **Left** and **Right**, to step through them. You sign in with a code or a QR code, so no password is typed on the TV (Emby's is typed on your phone).
- **Family profiles:** everyone who uses the TV can have [their own Home+](#family-profiles): their sign-ins and Continue Watching, the order of their apps, their look, wallpaper, Accessibility and language. Choose who's watching when the TV comes on, or switch from the Control Center.
- **Control Center, in Home+ and over other apps:** power, sound output, picture mode, OLED brightness, sleep timer, inputs, and HyperHDR / PicCap toggles — from the clock in Home+, or over playing video with the Settings button, its glass taking its colours from the picture behind it.
- **Inputs:** In **Settings → Display & OLED → Inputs**, **Off** (the default) keeps the usual app grid. **Row** adds glass capsules for Live TV and connected inputs above your apps; HDMI ports webOS already lists as apps still appear as tiles when disconnected. **Tiles** puts Live TV, HDMI ports (even when disconnected), and detected devices behind an AV receiver in the app grid. **Both** shows the row and the tiles. HDMI tiles use LG's port icons when available. Hiding an input tile keeps it out of both places. The row shows the input or device name and a green dot on the one you used last. Press **Up** from the top row to reach it, **OK** to switch, and **Left**/**Right** to scroll when there are more capsules (‹ ›). The Control Center's Inputs stay as they are.
- **Fifteen languages:** ships in English and fifteen draft translations across the launcher, Settings, the Control Center over other apps, toasts and TMDB details, switching live without restarting.
- **Accessibility:** guided setup with live previews, **Easy to Read**, **Calm**, and **Easy to Navigate** presets, adjustable text size, contrast, transparency, focus outlines, press/repeat timing, pointer sensitivity, **Learn Your Remote**, and spoken guidance synced with LG's Audio Guidance.
- **Recents:** an App Switcher for the apps you opened that are still running, most recent first. Apps webOS runs by itself (preloaded, or started again in the background) stay out. Open them, close them one by one, or close them all. Press **Back** on the first app to open Recents.
- **Your layout:** hold **OK** on an app to move it, move it to the front, sort all your apps by name, hide it or its own recommendations, or delete it from the TV (like tvOS's Delete App; LG's built-in apps, the Homebrew Channel, LG Input Hook and Home+ itself can't be deleted). Hidden apps collect in a "Hidden" tile at the end. **Sort by Name** sorts once, after asking: you can still move apps afterwards, and an app you install later comes after the others until you sort again.
- **Your home screen, all day:** optionally, the Home button opens Home+ instead of LG's home screen, closing an app comes back to it, and it's what you see after the TV starts. With [Home Chooser](#with-home-chooser) installed, Home Chooser sets what the Home button opens, and Home+ is one of its choices.
- **No ads:** no sponsored rows or tiles. Its network connections are listed in [Privacy and security](#privacy-and-security).
- **OLED care:** the picture drifts by a pixel every minute, and an idle Home+ dims, then goes black.
- **Light on the TV:** a native app (C, SDL2, OpenGL ES 2) that draws nothing while nothing moves. It shares the GPU happily with PicCap and HyperHDR.

## Requirements

- A **rooted** LG TV running **webOS 4 (2018) or later**, with the **[Homebrew Channel](https://github.com/webosbrew/webos-homebrew-channel)** installed. Whether yours can be rooted depends on its firmware: [CanI.RootMy.TV](https://cani.rootmy.tv/) says.
- **Tested on:** LG C3 (OLED), webOS 9.2.1 (firmware 23.20.59). People have also tried it on an LG C1 (webOS 6.5.3), an LG C4 (webOS 26), an LG QNED80 (webOS 25), an LG UN9070 (webOS 5.6.2) and an LG UM7400 (webOS 4.10); [COMPATIBILITY.md](COMPATIBILITY.md) says what each report covered. CI checks every build against LG's firmware for webOS 4 to 26 with [webOSbrew's compatibility checker](https://github.com/webosbrew/dev-toolbox-cli). If you try another TV, please [send a compatibility report](https://github.com/pbalazaar/home-plus/issues/new?template=compatibility.yml), whether it went well or not: on the TV, **Settings → About → Compatibility Report** shows a QR code for the form.
- **On webOS 4** (2018 and 2019 TVs), the Control Center opens in Home+ but not over other apps, so the Settings and Input buttons stay LG's, and there's no Sleep Timer or Default Home App: webOS 4 lacks what they need. So far one webOS 4 TV is known to run this version of Home+, so [a report](COMPATIBILITY.md#webos-4) from another is especially welcome.
- **On webOS 26**, the Control Center opens in Home+ but not over other apps, where the Settings and Input buttons open LG's own menus. Making them Home+'s at all needs LG Input Hook there; see [COMPATIBILITY.md](COMPATIBILITY.md#webos-26).
- **Optional:**
  - for Continue Watching, any of: a [Stremio](https://www.stremio.com) account and a Stremio app (in [Stremio Origin](#stremio-origin), **OK** plays a title from where you left off); a [Jellyfin](https://jellyfin.org) server and the Jellyfin app; a [Plex](https://www.plex.tv) server and the Plex app; an [Emby](https://emby.media) server and the Emby app;
  - a [Trakt](https://trakt.tv) account;
  - a free [TMDB](https://www.themoviedb.org) key, for what's popular on streaming apps, and a free Google Cloud project of your own, for your [YouTube subscriptions](#youtube-subscriptions);
  - [lginputhook](https://github.com/Simon34545/lginputhook), for a Home button without a flash, and the Settings and Input buttons, on TVs where Home+ can't add its own key filter (see [Home button](#home-button));
  - [Home Chooser](https://github.com/webosbrew/home-chooser), to choose what the Home button opens: Home+ or another launcher (see [With Home Chooser](#with-home-chooser)).

## Install

Home+ is in the [Homebrew Channel's app list](https://repo.webosbrew.org/apps/com.github.pbalazaar.homeplus/):

1. On the TV, open the **Homebrew Channel**.
2. Choose **Home+** in its list, which is in alphabetical order, and press **Install**.
3. Press **Launch**, or open **Home+** from the TV's app list.

To install a release by hand instead, download `com.github.pbalazaar.homeplus_<version>_all.ipk` from [Releases](../../releases) and install it with [webOS Dev Manager](https://github.com/webosbrew/dev-manager-desktop) (Apps → Install) or `ares-install`.

**What the first start does:** Home+ asks the Homebrew Channel for the root access its background service needs, restarts that service and links its boot script into the Homebrew Channel's startup scripts, so it's ready every time the TV starts. You'll see "Setting Up Home+" for a few seconds. The welcome screen offers **Accessibility** and a language picker before setup. Choose what Home opens, then use Left and Right to preview tiles for your apps. **Start Using Home+** saves the look, and so does **Add Family Profiles**, which goes on to [the others who use the TV](#family-profiles). You can also skip setup and change these choices later in Settings.

![The first setup: what the Home button opens, then the look of your apps and Add Family Profiles](docs/screenshots/setup.jpg)

With Home Chooser installed, **Home+** asks it to confirm your choice. **Not Now** leaves your current launcher alone. Without Home Chooser, switching from LG Home to Home+ starts a 60-second check. Choose **Keep Home+**, **Restore LG Home** or **Give Me More Time**. Back or a timeout restores LG Home.

If something stops it, the screen says what and offers **Try Again**:

| Screen | What it means |
|---|---|
| Homebrew Channel Needed | The Homebrew Channel isn't installed, or isn't running as root. |
| Couldn't Get Permission | The Homebrew Channel refused to give Home+ root access. Check that the TV is rooted and the Homebrew Channel is up to date. |
| Home+ Couldn't Start | Home+'s background service didn't answer. Restarting the TV usually fixes this. |

**Updating:** open **Home+** in the Homebrew Channel and press **Update**. The button is greyed out when you already have the latest release, and it works whichever way Home+ was installed. The Homebrew Channel doesn't tell you when there's a new release, but Home+ can: see [Release checks](#release-checks). An update resets the service's root access, and Home+ sets it up again the next time it starts.

### Release checks

**Settings → About → Check for Updates** looks for the latest Home+ release in the Homebrew Channel's app list. Turn on **Automatic Update Checks** to have Home+ check daily and show a notice on the Home+ screen.

If [Homecraft](https://github.com/mbenitez343/homecraft) is installed, the notice offers **Open Homecraft**. Otherwise it offers **Open Homebrew Channel**. In the store, choose **Home+** and press **Update**. Home+ itself never downloads or installs a package.

**Keep Current Version**, including Back on the notice, hides that release across restarts. Only a newer release shows another notice. Manual checks still show a kept release. If you open either store and come back without updating, the notice returns the next time Home+ starts up, for instance after the TV restarts.

## Using Home+

| Key | What it does |
|---|---|
| Arrows, **OK** | Move and open. Hold **OK** for an app's options, or a Jellyfin or Stremio Origin title's. |
| **Back** | Closes a menu, steps out of Continue Watching or the clock, then jumps to the first app. On the first app it opens Recents. It never leaves Home+. |
| **Red** | Recents |
| **Green** | Settings |
| **Yellow** | The focused app's options |
| **Blue** | Move the focused app (press again when it's in place) |

![Recents, an App Switcher like tvOS's](docs/screenshots/recents.jpg)

**Magic Remote pointer:** Home+ opens with D-pad navigation and the pointer hidden. Move the remote deliberately to point and click. Pressing an arrow hands control back to the keys: then OK presses what the keys focused, wherever the cursor happens to be. Moving the pointer a short way gives it control again.

**To open the Control Center**, press **Up** from the top row until the time and your profile picture at the top right light up, then **OK**. The remote's Settings button can open it from anywhere (see below). On Stremio, Jellyfin, Plex or Emby, Up goes into Continue Watching first, as the chevron above the dock shows.

The remote's own **Settings** and **Input** keys open LG's menus, and apps never receive them. Where Home+ can catch them (on the C3 by itself; elsewhere, and with [Home Chooser](#with-home-chooser) installed on webOS 6 to 9, with LG Input Hook: see [Home button](#home-button)), **Settings → Remote & Startup** can give them to Home+. **Settings Button** makes the Settings key open the Control Center, over Home+ and over any other app or input too, where it opens on top of what's playing and the video carries on underneath (see below). **Input Button** makes the Input key open the Control Center's inputs on their own: **OK** switches to one, and **Back** or the Input key again closes them.

![Settings](docs/screenshots/settings.jpg)

![Control Center](docs/screenshots/control-center.jpg)

**Control Center**, like tvOS's, opens from the clock with two tabs at the top: profiles and the controls. It starts on the controls; press **Up** from their first row to reach the tabs, then **Left** for the profiles. The controls are glass tiles for **Power Off**, **Wi-Fi** (your network; OK opens LG's network settings), **Screen Off** (sound keeps playing; any key brings the picture back), **Sound** (OK switches between TV speakers and HDMI ARC or eARC, and any other output the TV has used, like Optical: not a full picker), **Sleep Timer** (the minutes left; OK steps through LG's 10 to 240 minutes, and the TV turns off when it runs out), **Picture** (the picture mode; OK lists the modes LG offers for what's on, which differ for HDR and Dolby Vision), **Eye Comfort** (OK turns it on or off), and round buttons for **Inputs** (Live TV and the HDMI ports by LG's names, with what's plugged in, like "Soundbar · PS5"), **Recents**, **Accessibility** and **Settings**. Up from the tabs, or **Back**, closes it. A name too long for its tile scrolls while the tile has focus. Picture and Inputs open their list in the Control Center's place.

**Over other apps** (with **Settings Button** set to the Control Center), the Settings key opens the same Control Center on top of what's playing, where LG's Quick Settings would open, and the video keeps playing under it. Its glass, like tvOS's, takes its look from the picture behind it: the TV hands Home+ a small frame of the video up to ten times a second (as fast as the TV can capture it, and once a second while the picture stands still), blurred, so the glass carries the picture's colours rather than its detail, and the corner behind the clock dims only where the picture is bright (a channel's logo, say). The TV can't always capture its video: protected video (Netflix and the like) gives no frames, and nor does any video while PicCap captures it, as the TV captures video for one app at a time. The glass is then a clear tint, unless **Blur Over Video** (Settings → Control Center) pauses PicCap while the Control Center is open. Everything works there as in Home+, editing too, with Home+'s focus sounds and its Reduce Motion and Reduce Transparency settings; **Back** closes it, and so does the Settings key again.

![Control Center over playing video](docs/screenshots/control-center-overlay.jpg)

**Settings** and **Recents** open there too, and the video keeps playing under them. Settings is the same two panes as in Home+, and what you change takes effect at once. A few things are for Home+'s own screen, and the hint line says so when **OK** would go there: signing in and out of **Accounts**, **Language**, **Hidden Apps**, **Check for Updates**, **About**'s QR codes and notices, and **Remove Home+**. Recents is a strip of app cards along the bottom of the screen, with the same keys as in Home+. It starts on the app before the one you're in, so **OK** flips back to it, and **Close All** asks first, because it closes what's playing too.

![Add a Control](docs/screenshots/control-gallery.jpg)

**Make it yours**, like iOS 18's: hold **OK** on a control and choose **Edit Controls**. The controls wobble; **OK** picks one up and the arrows move it, holding **OK** changes its size (Small, Wide, Large) or removes it, and the **+** slot adds one: **Sound Mode**, **OLED Brightness**, **Energy Saving**, **Game Optimizer** and **Dynamic Tone Mapping** (whichever your TV has), and **Ambient Light** and **Screen Capture** when HyperHDR and PicCap are installed (they turn HyperHDR's LEDs and PicCap's capture on and off). There's room for seven rows: a size or a control that doesn't fit is refused, and the Control Center says so. **Reset** puts it back, and **Back** is done; every change is saved as you make it. Each action is also a service method, so a script, a home automation or a key-mapping tool running on the TV can use it with `luna-send` (as root: Home+'s luna methods answer only `luna-send` and Home+ itself, not other apps):

```sh
luna-send -n 1 luna://com.github.pbalazaar.homeplus.service/control '{"action":"screenOff"}'
# actions: powerOff, screenOff, sound ("next" or an output), sleepTimer ("next", "off" or minutes),
#          pictureMode (a mode, like "cinema" or "filmMaker"), eyeComfort ("next", "on" or "off"), input (an input's app id),
#          run (a control's id, like "soundMode" or "ambientLight": it steps or switches), reset (the default controls)
```

**Settings** is two panes: its sections down the left, each with its icon, and the rows of the one in focus on the right, each with a line on what it does. **Up** and **Down** move through the sections, **OK** or **Right** goes into one, and **Left** or **Back** comes back out. A row with a value (On or Off, a time, a choice) shows it between **‹ ›**: **Left** and **Right** change it where it is. A line at the bottom says what the keys do.

| Section | What's there |
|---|---|
| **Remote & Startup** | Home, startup, Settings and Input buttons, Learn Your Remote, and Advanced Settings for Default Home App and No Flash where supported. Home Chooser manages Home when installed. |
| **Display & OLED** | Dim After, Turn Off After, Pixel Shift, Calm Colours (dark app backgrounds, so ambient lights don't flood the room), whether the Top Shelf turns pages by itself, Top Shelf Details (Off, Compact or Full), Wallpaper (a picture of your own, or an Immich album's photos, behind apps with no artwork and behind the apps below the top row; with an album, New Picture says how often it changes; with a TMDB key too, Apps Without Artwork chooses between it and Trending Now), and Inputs (Off, Row, Tiles or Both) |
| **App Tiles** | Default, Dark, Clear or Tinted, and Tinted's colour |
| **Control Center** | Blur Over Video (with PicCap installed, where the Settings button opens the Control Center over other apps): pauses PicCap's capture while the Control Center is open over an app, so its glass can blur the video |
| **General** | Language, focus sounds, a 12-hour or 24-hour clock, and Hidden Apps (once you've hidden one) |
| **Accessibility** | Preview Standard, Easy to Read, Calm and Easy to Navigate. Adjust text size, contrast, transparency, app names and spacing, focus, motion, press timing, pointer sensitivity, sounds, spoken guidance and tips. |
| **Accounts** | Whose accounts these are and **Add Profile**, with **Choose Profile on Wake** once there are two ([Family profiles](#family-profiles)); Stremio, Stremio Origin, Trakt, Jellyfin, Plex, Emby, YouTube and TMDB: whether each is connected (Stremio Origin: paired), signing in and signing out |
| **TV Settings** | LG's own settings apps |
| **About** | Version, release checks, whether Home+ is set up, the last remote key it ignored, licence, a QR code for this page (**Home+ on GitHub**) and one for the form that says how Home+ runs on your TV (**Compatibility Report**), **Acknowledgements**, and **Remove Home+** (undoes everything and uninstalls, see below) |

![App tiles: Default, Dark, Clear and Tinted](docs/screenshots/app-icons.jpg)

**App Tiles** (in Settings) changes every app's tile, like iOS 26's icon styles. **Default** keeps each icon's own colours. **Dark** puts the logo on a dark tile in its own colours: a light icon's black lettering turns light, and a white logo on a coloured icon takes that colour, as Prime Video's does. **Clear** turns the tiles to frosted glass with white logos, coloured by the picture behind them. **Tinted** is glass in a colour, with the logo in a pale tint of it.

![App Tiles in Settings, with Tinted's colours](docs/screenshots/app-icons-settings.jpg)

With Tinted on, ten colours appear under the four looks: **Left** and **Right** pick one, and the tiles behind the menu change as you go (with the pointer, click one).

![TV inputs as a row of capsules above the apps, and as tiles among them](docs/screenshots/inputs.jpg)

**Inputs** (in Display & OLED) puts Live TV and the TV's HDMI inputs on the home screen: as a **Row** of glass capsules above your apps, with a green dot on the one you used last, as **Tiles** among the apps, or **Both**.

### Languages

![Home+ in Español, Deutsch and Simplified Chinese](docs/screenshots/languages.jpg)

Home+ ships in English and fifteen draft translations (`ca`, `cs`, `de`, `es`, `fr`, `hu`, `it`, `nl`, `pl`, `pt-BR`, `ru`, `sv`, `vi`, `zh-Hans`, `zh-Hant`), covering the launcher, Settings, the Control Center over other apps, toasts, the keys phone page, and TMDB titles, synopses and logos.

- **Automatic** (the default in **Settings → General → Language**) follows your TV's menu language for translations a native speaker has reviewed (**checked**).
- A **draft** translation has not been reviewed by a native speaker yet, so Automatic won't switch to it unasked: Home+ offers it once if your TV is set to that language, and you can pick any language at any time in **Settings → General → Language**. Switching applies immediately without restarting.
- Spot a wrong or awkward line? While using a draft, open **Settings → General → Language → Report a Wrong Line** for a QR code to the [translation form](https://github.com/pbalazaar/home-plus/issues/new?template=translation.yml), or see [TRANSLATING.md](TRANSLATING.md) to edit a file or mark a language as checked.

## Continue Watching

Focus Stremio, Jellyfin, Plex or Emby in the top row, and the Top Shelf shows what you're partway through there: one title at a time, with its picture, its logo and how far you are, turning to the next every 10 seconds. Press **Up** (the chevron above the dock says you can), then **Left** and **Right**, to step through them.

![Continue Watching in the Top Shelf](docs/screenshots/continue-watching.jpg)

Sign in under **Settings → Accounts**, or hold **OK** on the app and choose **Sign In**. The TV shows a code, and a QR code where the service has one; you approve it on your phone or computer, where you're already signed in. No password is typed on the TV: [Emby](#emby), which has no code, takes yours on your phone.

![Signing in to Plex with a QR code](docs/screenshots/plex-signin.jpg)

Pressing **OK** on a Jellyfin card plays the title in the Jellyfin app ([how](#jellyfin)), and so does a Stremio card in [Stremio Origin](#stremio-origin). On other cards it opens the app: apps on LG TVs can't be opened at a specific title from outside, so a notification names the title, ready to pick from the app's own Continue Watching.

### Family profiles
Everyone who uses the TV can have their own Home+: their sign-ins and Continue Watching, their apps' order and which are hidden, App Tiles, wallpaper, Accessibility, Control Center, language, and the rest of Home+'s settings.

![The profiles in the Control Center](docs/screenshots/profiles.jpg)

1. Go to **Settings → Accounts → Add Profile** (or the Control Center's profiles tab) and scan the QR code. On your phone, type the new person's name and, the first time, yours. Each can have a picture too: a photo of your own, or one of the avatars there. The first setup offers this as well, with **Add Family Profiles** on its last step.
2. The picture beside the clock is now that of whoever is using the TV: their own, or their initial on a colour. To switch, open the Control Center, press **Up** to its tabs and **Left** to the first one, and choose a profile. Home+ becomes theirs, and the Top Shelf's Continue Watching shows their titles.
3. Once you've switched to someone, sign in to their services under **Settings → Accounts**. A new person starts with Home+ as it is at that moment, and with the Stremio account that was signed in, as families often share it; you can sign them out of it. What either changes from then on is theirs alone.

![Who's Watching?, as the TV comes on](docs/screenshots/whos-watching.jpg)

When the TV comes on, Home+ asks **Who's Watching?** the first time it's in front; **Back** goes on as the last person. To stop it asking, turn off **Settings → Accounts → Choose Profile on Wake**. Names, pictures, colours and removing someone are under **Settings → Accounts → Profiles**. What belongs to the TV stays the same for everyone: the Home button and the remote's keys, update checks, the TMDB key, and LG's own settings, except Audio Guidance, which goes with each person's **Spoken guidance**. There's no lock: anyone at the TV can switch.

Home+ switches its own lists only. Each app still opens as whoever is signed in inside it, or on its own "who's watching" screen. If the Jellyfin app is signed in as someone else, Home+ opens it without playing the title and says so, to keep your progress apart.

### Stremio

1. Go to **Settings → Accounts → Stremio**.
2. Scan the QR code, or go to <https://link.stremio.com> and enter the code.

You can also sign in over SSH (Homebrew Channel → Settings → SSH Server):

```sh
luna-send -n 1 luna://com.github.pbalazaar.homeplus.service/stremioLogin '{"email":"you@example.com","password":"…"}'
```

The password goes only to `api.strem.io`. Either way, the TV keeps only the session key that Stremio returns.

### Stremio Origin

[Stremio Origin](https://github.com/stremio-origin/webos) is a Stremio app for webOS, from Homebrew Channel. Its Top Shelf is Stremio's Continue Watching, and **OK** on a title opens it in Stremio Origin as its own Continue Watching does: from where you left off, with the stream it kept for the title. A title that isn't in its Continue Watching opens on its page. If Stremio Origin is already open, it restarts to take the title. Hold **OK** on a title for **Play From Beginning** and **Open Stremio Origin**.

**Play From Beginning** needs Home+ paired with Stremio Origin. Home+ pairs with it the way its phone remote does, once:
1. Hold **OK** on a title in its Top Shelf, choose **Play From Beginning**, then **Pair With Stremio Origin** (or go to **Settings → Accounts → Stremio Origin**).
2. Stremio Origin opens and shows a four-digit code at the top of its screen. Note it, then press **Home**.
3. Type the code in Home+: **Left**, **Right** and **OK** on its row of digits, or the remote's number keys.

From the beginning, Stremio Origin picks the stream with its own best-stream rules, as it does for its phone remote. Home+ talks to it on the TV itself. **Settings → Accounts → Stremio Origin** unpairs; Stremio Origin keeps its last eight pairings and forgets older ones. **OK** opens a title in Stremio Origin 1.2 or later; with an older one, **OK** also needs the pairing, and plays the title from where you left off with those rules.

### Trakt

Trakt's paused playback joins the same row. Stremio also reports to Trakt, so a title can appear in both; Home+ shows it once. Trakt doesn't record which app played something, so its titles open in Stremio.

Trakt needs an API app of your own (it's free):
1. Create a Development app at <https://developer.trakt.tv/apps>, with `http://localhost` as the reply URI. Copy its Client ID. Older apps with a Client Secret still work.
2. On the TV, go to **Settings → Accounts → Trakt** and scan the QR code
   with your phone, on the same network as the TV. Paste the Client ID into the page it opens.
   Or, over SSH:
   ```sh
   luna-send -n 1 luna://com.github.pbalazaar.homeplus.service/traktSetup '{"clientId":"…"}'
   ```
3. Go to **Settings → Accounts → Trakt** again, then enter the code it shows at <https://trakt.tv/activate>.

### Jellyfin

![Jellyfin's Continue Watching in the Top Shelf](docs/screenshots/jellyfin.jpg)

Sign-in uses Jellyfin's Quick Connect, so the server needs it turned on (**Dashboard → General → Enable Quick Connect**).
1. Go to **Settings → Accounts → Jellyfin**. Home+ finds the server on your network and shows a six-digit code.
2. In a Jellyfin app where you're signed in, open **Settings → Quick Connect** and enter the code.

The titles are what you're partway through, then the next episode of each show you're watching. The Accounts row appears once the Jellyfin app is installed.

Press **Up** to reach the titles, then **OK** on one: the Jellyfin app opens and plays it from where you stopped (a next episode, from its start). Hold **OK** on a title for **Play From Beginning** and **Open Jellyfin**.

Home+ asks your server to tell the app what to play, so the app must be signed in to that server as the same user as Home+ (or Home+ as an admin allowed to control other users). A TV renamed in Jellyfin's dashboard isn't found. If the app can't be reached in time, it stays open and a notification names the title, ready to pick from its Continue Watching.

**A server Home+ can't find** (on another network, or behind a reverse proxy): if Home+ doesn't find it, choose **Enter Address on Phone** to scan a QR code and enter the server URL from your phone (or open the same page from **Settings → Accounts → TMDB**). You can also set it over SSH, then sign in as above.

```sh
luna-send -n 1 luna://com.github.pbalazaar.homeplus.service/jellyfinServer '{"url":"https://jellyfin.example.com"}'
```

### Plex

1. Go to **Settings → Accounts → Plex**.
2. Scan the QR code, or go to <https://plex.tv/link> and enter the code.

Home+ then picks your server, one you own first, and reaches it on your network when it can. The titles are the server's Continue Watching (On Deck on older servers). The Accounts row appears once the Plex app is installed.

### Emby

Emby has no code to approve, so you sign in with the user name and password you have on your server (an Emby Connect account won't do), typed on your phone:
1. Go to **Settings → Accounts → Emby**, and scan the QR code with your phone, on the same network as the TV.
2. On the page it opens, check your server's address, which Home+ fills in if it finds a server on your network, and enter your user name and password.

Home+ keeps the token your server answers with, not your password. The password isn't encrypted between your phone and the TV, nor between the TV and a server whose address starts with `http://`. So sign in on a network you trust, and use `https://` for a server outside it.

The titles are what you're partway through, then the next episode of each show you're watching. **OK** on one opens the Emby app. The Accounts row appears once the Emby app is installed.

### Popular on streaming apps (TMDB)

![Popular on Prime Video](docs/screenshots/popular.jpg)

Streaming apps (Netflix, Prime Video, Disney+, Apple TV, Max and others) show what's popular on them in their Top Shelf, like the Apple TV app's "What to Watch". The titles come from [TMDB](https://www.themoviedb.org), which needs a free key of your own:
1. Make a TMDB account, then go to **Settings → API** and request an API key (or copy the API Read Access Token).
2. On the TV, go to **Settings → Accounts → TMDB** and scan the QR code
   with your phone, on the same network as the TV. Paste the key into the page it opens. Or, over SSH:
   ```sh
   luna-send -n 1 luna://com.github.pbalazaar.homeplus.service/tmdbSetup '{"key":"…"}'
   ```

Home+ checks the key with TMDB before keeping it, and `{"key":""}` removes it. The catalogs are your TV's LG store country's; if you watch from elsewhere, give the two-letter country code with `{"region":"AL"}` (`""` goes back to the TV's). Apps with no picture of their own (Smart IPTV and the like, or YouTube with its recommendations hidden) rotate through what's trending on TMDB instead, under "Trending Now". With a [wallpaper](#wallpaper) they show that instead, unless **Settings → Display & OLED → Apps Without Artwork** says Trending Now.

![Trending Now in the Top Shelf](docs/screenshots/trending.jpg)

Apps that publish clickable recommendations show those titles in Top Shelf. **OK** opens a recommendation in its app. Home+ adds TMDB details only when TMDB also lists that title on the app in your TV's country. Unverified matches keep the app's title and use its artwork. For Prime Video, Joyn, Disney+, Apple TV, YouTube and apps served through LG's image proxy, Home+ asks the image server for a larger rendition when available and falls back to the supplied thumbnail. For small thumbnails with no TMDB backdrop or larger CDN rendition (such as Netflix without a TMDB key), Home+ looks up an HD backdrop via TVmaze (series) or Cinemeta and MetaHub (movies) and falls back to the supplied thumbnail. Availability data comes from [JustWatch](https://www.justwatch.com) through TMDB. Top Shelf Details set to Off skips these title lookups.

Don't want an app's recommendations? Hold **OK** on the app and choose **Hide Recommendations**. Its Top Shelf then shows what Home+ shows for an app that publishes none: what's popular on it, or what's trending. **Show Recommendations**, in the same place, brings them back. YouTube's, for one, look like a list for your TV's LG store country rather than yours; for your own, sign in to YouTube ([below](#youtube-subscriptions)).

For apps without compatible recommendations, Home+ shows the 10 most popular films and series TMDB lists for that service. These are refreshed every 12 hours; **OK** opens the app and names the title to search for.

### YouTube subscriptions

![New videos from your subscriptions in YouTube's Top Shelf](docs/screenshots/youtube-subscriptions.jpg)

Signed in to YouTube, its Top Shelf shows new videos from the channels you subscribe to, newest first, without Shorts or live streams. **OK** plays one in the YouTube app. YouTube doesn't give other apps your home feed, but it does give your subscriptions, through a free Google Cloud project of your own:
1. In the [Google Cloud console](https://console.cloud.google.com/), create a project. In **APIs & Services → Library**, find **YouTube Data API v3** and enable it.
2. Open **Google Auth Platform** (the OAuth consent screen) and get started: an app name, your email, and **External** as its audience. Then, in **Audience**, choose **Publish app**. Google signs an app still in Testing out after 7 days, so publish it before you sign in.
3. In **Clients**, create a client of the type **TVs and Limited Input devices**. Copy its Client ID and Client secret: Google shows the secret only once.
4. On the TV, go to **Settings → Accounts → YouTube** and scan the QR code with your phone, on the same network as the TV. Paste the Client ID and secret into the page it opens.
5. Go to **Settings → Accounts → YouTube** again, then enter the code it shows at <https://www.google.com/device>. Your app isn't one Google has reviewed, so it says it hasn't verified it: choose **Advanced**, then **Go to** your app's name.

Home+ asks Google only to view your YouTube account. It takes up to 200 of your subscriptions and each one's three newest videos, and shows the 15 newest. A project may spend 10,000 units a day and each channel costs one or two, so the list is fetched when you focus YouTube, no more than every 30 minutes (less often with many subscriptions). **Settings → Accounts → YouTube** signs out; YouTube's Top Shelf then shows its own recommendations again, or what's trending if you've hidden them.

### Wallpaper

![A wallpaper of your own behind the apps, here as clear glass tiles](docs/screenshots/wallpaper.jpg)

A picture of your own shows in two places. An app with no artwork of its own (the Homebrew Channel, a browser, LG's apps with their stock backgrounds) shows a glow taken from its icon in the Top Shelf, and your picture takes the glow's place. And once you move below the top row, it's behind your apps (dimmed, so they stand out), in place of the Top Shelf's picture, blurred. To send one:
1. On the TV, go to **Settings → Display & OLED → Wallpaper** and scan the QR code with your phone, on the same network as the TV.
2. On the page it opens, choose a picture. The page shows it cut to the shape of the TV's screen, around its middle; **Send to TV** sends it.

Your phone's browser shrinks the picture to the TV's size before sending it (1920×1080 at most), so a large photo is fine; one that's under 640×360 once cut is turned down. Home+ keeps one picture, on the TV only: **Wallpaper → Choose Another Picture** replaces it, and **Remove Wallpaper** brings the glow back. In the Top Shelf, apps with artwork of their own, and titles with a picture, keep theirs: if every app in your top row has its own, you'll see your wallpaper once you move down a row. High Contrast keeps its plain dark background behind the rows.

With a TMDB key, apps with no artwork show what's trending rather than a glow. Once there's a wallpaper they show it instead, and **Settings → Display & OLED → Apps Without Artwork** chooses between the two for the Top Shelf; below the top row the wallpaper shows either way.

#### From an Immich album

If you keep your photos on a server of your own with [Immich](https://immich.app), the wallpaper can come from one of its albums, another photo every day:
1. In Immich, open the album, choose **Share**, then **Create link**. Leave its password empty, and don't let it expire. Copy the link.
2. On the TV, go to **Settings → Display & OLED → Wallpaper** and scan the QR code. On the page it opens, paste the link under **Or an Immich Album** and choose **Use This Album**. Home+ tries it at once: the first photo appears on the TV, or the page says what's wrong.

Home+ shows the album's landscape photos in mixed order, each once before any comes again, and leaves out portraits and videos. Photos you add to the album later join in. **New Picture**, the row under Wallpaper, changes it every 15 minutes, every hour or every day, and **Wallpaper → Next Picture** changes it now. A picture you send from your phone takes the album's place, and an album the picture's; **Remove Wallpaper** forgets the album too.

- **What stays on the TV** is the link and the photo on show. While your server is off, that photo stays.
- **The link must work from the TV:** at home, your server's address on your network will do. The link lets Home+ see that one album and nothing else on your server.
- **The previews Immich makes must be JPEG,** as they are unless its administrator changed them (**Administration → System Settings → Image Settings → Preview Settings → Format**): the TV can't open WebP or JPEG XL.
- **After an update of Immich** the photos could stop changing until Home+ catches up, as Immich doesn't promise that the calls Home+ reads an album with stay as they are. It was tried with Immich 2.7.5 and 4.0.1.

## Home button

**Learn Your Remote** highlights the physical buttons using [LG’s 2023 C3 Magic Remote drawing](https://www.lg.com/us/support/pdf/remotes/2023-Magic-Remote-MR23.pdf). Shortcut keys can differ by model and region. The guide shows the current assignments. To reach the Control Center with the arrows, move up until the clock has focus, then press OK. When a carousel is visible, the first Up selects a title.

**Accessibility** changes the Home+ interface. Easy to Read shows four apps per row with names, a stronger focus outline and high contrast. Calm reduces motion and transparency and stops automatic rotation. Easy to Navigate uses five apps per row, slower button repeat and a longer hold. Spoken guidance is opt-in and requires the TV’s speech service. Pointer sensitivity adjusts how much movement switches control from the arrows to the pointer.

With **Settings → Remote & Startup → Home Button** set to **Home+**, Home+ watches for LG's home screen and opens itself instead. Without No Flash (below), LG's home screen shows for a moment first.

**Default Home App**, in **Remote & Startup → Advanced Settings**, offers **LG Home** or **Home+**. Home+ first checks that the TV reports support, that LG Home is available for recovery, and that it can read the current default. Enabling it briefly opens LG Home, then checks that the TV’s default-Home route opens Home+. A separate recovery process restores the original setting if that check fails or the package becomes unavailable. LG Home stays installed and can still be opened directly. Choosing **LG Home**, turning **Home Button** off, or using **Remove Home+** restores the saved default. No Flash is not used alongside this mode.

**Open Home+ at Startup** is a separate, opt-in choice. On opens Home+ once after a full TV startup, from LG Home, Live TV or an input; an app already opened during startup is left alone. With **Default Home App** set to **Home+**, On also opens Home+ directly from an idle screen on a normal power-button wake, where the TV reports its power-on reason. Network and HDMI/CEC wakes keep their requested app or input. Resumed apps and explicit app or input choices stay in front. For a direct start without LG Home appearing first, turn LG’s Home Auto Launch off in its startup settings. On TVs without the power-on reason API, the existing return from Live TV or LG Home remains available. Off follows the TV’s own startup behaviour. Home+ does not change LG’s power-on or input settings.

Default Home support is checked on each TV rather than inferred from its webOS version. A TV without the required profile, APIs or recoverable LG Home keeps the existing Home-button methods. Package/runtime compatibility covers webOS 4 and later; this does not establish that every model supports system default Home (webOS 4 doesn't). Physical validation is currently limited to the OLED65C4PSA on webOS 26. HDMI-CEC wake remains unverified.

Leaving an app (its own Exit, or Back on its first screen) comes back to Home+ too, without LG's home screen: Home+ opens as soon as the app has closed, before webOS would open LG's (it waits a second for that). Coming back, the home screen comes into focus where you left it, on the app you opened, as tvOS's does.

**No Flash**, in **Remote & Startup → Advanced Settings**, keeps LG's home screen from showing at all: the Home button opens Home+ directly. Settings offers it only on TVs where it works, and giving the Home button to Home+ (the welcome question, or **Home Button** in Settings) turns it on there. On the C3, Home+ adds a key filter of its own to the ones LG's compositor runs on each key press, ahead of LG's handling of the Home button. The filter is held in memory only: restarting the TV removes it, and Home+ adds it again when it starts. Home+ takes it out when no button needs it, or when you remove Home+. The Settings and Input buttons' choices (see [Using Home+](#using-home)) use the same filter. On TVs where LG's home screen is a web app, No Flash replaces LG's home page in memory while Home+ runs instead; nothing on disk changes.

On TVs where Settings doesn't offer No Flash, use lginputhook (1.5.1 or later, from the Homebrew Channel). It catches the Home button before LG's home screen starts. In the LG Input Hook app, add a keybind for button **773**, choose **Launch App** and pick **Home+**. Or put this in `/home/root/.config/lginputhook/keybinds.json`:

```json
{"773": {"action": "launch", "id": "com.github.pbalazaar.homeplus"}}
```

Home+ turns that keybind into a command that opens Home+ only while it's installed, and LG's home screen otherwise, so the Home button keeps working if Home+ is ever removed without **Remove Home+**. The Settings and Input buttons' keybinds (see [Using Home+](#using-home)) fall back to LG's Quick Settings and Input picker the same way.

If LG Input Hook already has that keybind, it catches the Home button before Home+'s key filter could, so Settings doesn't offer No Flash: you have it already.

### With Home Chooser

[Home Chooser](https://github.com/webosbrew/home-chooser), from the Homebrew Channel, is one app that sets what the Home button opens, whichever launcher you use. While it's installed, Home+ leaves the Home button to it. Home+ no longer opens itself over LG's home screen, when an app closes or after standby, and Settings no longer offers No Flash, Default Home App or Open Home+ at Startup. Home+ also undoes what it set up for the button: its LG Input Hook keybind for button 773, Default Home App, No Flash (also when it was left on from before an update), and its key filter on webOS 6 to 9, where Home Chooser's own Home filter goes in the same list. A keybind for button 773 that you make in LG Input Hook while Home Chooser is installed is yours: Home+ leaves it as you made it.

When the TV starts, Home+ leaves it to Home Chooser to open what you chose there, with one exception: on webOS 6 to 9, with Home+ as your choice, it doesn't wait. It opens as soon as LG's home screen shows, once, unless an app you've just picked there is on its way. If that doesn't work, Home Chooser opens Home+ a little later, as it does for any launcher.

To make Home+ your Home, pick it in Home Chooser, or press OK on **Settings → Remote & Startup → Home Button** (it says **Home Chooser**): Home+ asks Home Chooser, and Home Chooser asks you to confirm. The welcome's Home question asks it the same way.

Installing Home Chooser along with an update of Home+? Update Home+ and open it once first. An update resets Home+'s root access, and Home+ needs it to hand the Home button over to Home Chooser.

With LG Input Hook, the Settings and Input buttons work as before. Without it, on webOS 6 to 9 nothing takes those two buttons for Home+, so they open LG's Quick Settings and Input picker. Remove Home Chooser and Home+'s own **Home Button** setting applies again (add the keybind for button 773 again if you used one).

## OLED protection

A home screen keeps bright, static things in place for hours, so Home+ adds to LG's own Pixel Refresher and Screen Shift:
- **Pixel orbit:** every minute the whole picture moves by one pixel along a slow path, never more than 4 px from centre.
- **Idle dimming:** after 2 minutes without input, everything but the focused tile dims.
- **Black screen:** after 10 minutes it fades to black and stops drawing. The first key press only wakes it.

Change the timings, or turn any of these off, in **Settings → Display & OLED**. Calm Colours keeps app backgrounds dark there too, which HyperHDR and other ambient lights pick up.

## Removing Home+

**Settings → About → Remove Home+** undoes everything Home+ set up, then uninstalls it:
- it turns off the Home button takeover, puts back the TV's default Home app, and takes its key filter out of LG's compositor;
- it deletes its boot script, the boot script's log, its settings and your wallpaper;
- it deletes its sign-ins and keys (Stremio, Stremio Origin's pairing, Trakt, Jellyfin, Plex, Emby, TMDB, YouTube) from the TV. To also end its sessions with Stremio and your Jellyfin or Emby server, and its access to YouTube, sign out under **Settings → Accounts** first;
- it removes its lginputhook keybinds, the Home, Settings and Input keys' (your others stay);
- it deletes the root access files the Homebrew Channel created.

**If Home+ won't open,** do the same by hand over SSH:

```sh
rm -f /var/lib/webosbrew/init.d/50-homeplus /var/lib/webosbrew/homeplus-boot.log* /var/lib/webosbrew/homeplus-boots.log
rm -rf /var/lib/homeplus
luna-send -n 1 luna://com.webos.appInstallService/dev/remove '{"id":"com.github.pbalazaar.homeplus"}'
```

If you added the lginputhook keybinds, delete them in the LG Input Hook app. If you enabled **Default Home App**, leave `/var/lib/webosbrew/homeplus-default-home` in place until the recovery helper has restored LG Home after `dev/remove`.

**If Home+ is removed another way** (from the Homebrew Channel, say), it can't tidy up after itself, but what it leaves behind does nothing. The boot script is a link into Home+'s package, so it goes with Home+, and the Homebrew Channel skips the link left behind. The Home, Settings and Input keybinds check for Home+ first, and without it open LG's home screen, Quick Settings and Input picker, as the buttons do without Home+. Its key filter stays in LG's compositor until the TV restarts, and does the same. What stays, to delete by hand if you like: those keybinds (in the LG Input Hook app), the link and its logs (the first line above), and your settings, sign-ins and pictures (`/var/lib/homeplus`). Keybinds you made yourself for other buttons that open Home+ do nothing once it's gone, so delete those too.

If the TV ever has trouble booting, the Homebrew Channel's failsafe skips boot scripts after a crash during start-up, so the TV comes back without Home+'s. Turning the TV off, or restarting it, in the first minute or so after turning it on counts as such a crash too. The next start-up then runs no boot script at all (not Home+'s, not LG Input Hook's, not anyone else's), the Home button opens LG's home screen, and the Homebrew Channel says "Failsafe mode" and offers to reboot. `/var/lib/webosbrew/homeplus-boots.log` shows those start-ups (see Troubleshooting).

## Troubleshooting

- **Home+ is stuck on a setup screen:** press Try Again. If that doesn't help, these logs on the TV say why:
  - `/tmp/homeplus-service.log`: the service, since it last started (`homeplus-service.log.1`: the time before). A restart of the TV empties `/tmp`.
  - `homeplus-native.log`: the launcher's own log, inside its app sandbox. Find it with `find / -name homeplus-native.log`.
  - `/var/lib/webosbrew/homeplus-boot.log`: the boot script, at the last start-up (`homeplus-boot.log.1`: the one before).
  - `/var/lib/webosbrew/homeplus-boots.log`: every start-up, kept across restarts: when the boot script started and finished, when the service started, when Home+ was first on screen ("Home+ in front", with the seconds since the TV came on), and what came of it when Home+ had to start LG Input Hook.
- **The Home button still opens LG's home screen:** check **Settings → Remote & Startup → Home Button** (with Home Chooser installed, choose Home+ in Home Chooser). If you use lginputhook, restart the TV after changing its keybinds. With No Flash, `/tmp/homeplus-service.log` has a `key filter:` line, with the buttons it takes, whenever Home+ adds or changes its key filter.
- **The Settings or Input button opens LG's own screen again:** where LG Input Hook catches those buttons (see [Home button](#home-button)), it may not be running: its start-up script removes itself after a single failed start. Home+ starts it again about a minute after the TV comes on, or when you choose Home+'s screen for the button in **Settings → Remote & Startup**. If Home+ says it didn't start, open the LG Input Hook app once. After a start-up in failsafe mode (see above), Home+ leaves it alone until you choose it there.
- **Now and then the TV starts without Home+:** look in `/var/lib/webosbrew/homeplus-boots.log`. A start-up whose line says "Home+'s boot script didn't run in this start-up" is one the Homebrew Channel started in failsafe mode (see above), usually because the TV was turned off within a minute of being turned on. Restart the TV once, and give it a minute before turning it off again.
- **No Continue Watching:** sign in under **Settings → Accounts**, and make sure the app's tile is in the top row.
- **A streaming app shows a glow or your wallpaper, not what's popular:** check **Settings → Accounts → TMDB**, and that the app's name is one TMDB lists for your TV's country.
- **"No Jellyfin server found":** the TV and the server must be on the same network, with the server's auto-discovery on (it is by default). Or give Home+ its address (see [Jellyfin](#jellyfin)).
- **Immich: "Home+ couldn't reach that server":** open the link in a browser on your phone, on the same Wi-Fi as the TV. If it opens there but the TV can't reach it, use the server's address on your network (`http://`, its IP address and usually port 2283). **"This TV doesn't trust that server's certificate":** the server made its certificate itself; use its `http://` address at home, or a certificate your phone accepts without a warning. **"That server doesn't answer as Immich does":** if the link starts with `http://` and your browser changes that to `https://`, paste the one your browser shows.
- **Plex: "none of your servers answered":** the server must be running and reachable from the TV. If it's only reachable from outside, turn on Remote Access in Plex.
- **Emby: "Home+ couldn't reach that server":** the server must be running and reachable from the TV, and its address on the phone's page needs `http://` or `https://` and usually a port (Emby's own is 8096).

## Questions

**Will it harm my TV?** Home+ runs a background service with root access and sets up a boot-script link, a key filter in LG's compositor that a restart clears, and optional LG Input Hook keybinds. Root access and boot changes carry risk; testing on one TV cannot guarantee safety on every model or firmware. The key filter and the keybinds fall back to LG's buttons when Home+ is gone. If the TV has trouble starting, the Homebrew Channel's failsafe can skip boot scripts. [Removing Home+](#removing-home) explains cleanup, including what a plain uninstall leaves behind.

**Can I go back to LG's home screen?** Yes. **Settings → Remote & Startup → Home Button** gives the Home button back to LG (with Home Chooser installed, choose LG Home in Home Chooser), and **Settings → About → Remove Home+** removes its setup and uninstalls.

**Does it work without root?** No. Opening apps, the Home button and the Control Center all need the root access the Homebrew Channel gives.

**Does it remove LG's ads everywhere?** No, only from the home screen, since Home+ replaces it. LG's screensaver, Live TV and its own apps are unchanged.

**Why does LG's home screen flash when I press Home?** Without [No Flash](#home-button), Home+ can only replace LG's home screen once it has appeared. With it, the Home button opens Home+ directly.

**Why do I need my own TMDB, Trakt or Google keys?** Home+ doesn't come with keys of its own, so each TV uses its own. They're free, and you paste them on your phone from a QR code, with no typing on the TV. Plex, Jellyfin, Emby and Stremio need no key.

**Does it work on my TV?** Maybe. Besides the author's LG C3 (webOS 9.2.1), people have tried it on an LG C1 (webOS 6), an LG C4 (webOS 26), an LG QNED80 (webOS 25), an LG UN9070 (webOS 5.6) and an LG UM7400 (webOS 4.10); other models and versions are untested. [COMPATIBILITY.md](COMPATIBILITY.md) has the list, and a report from your TV, good or bad, adds to it.

## Privacy and security

- **What Home+ connects to:** Stremio's and Trakt's APIs when you sign in, `plex.tv` and your Plex server, your Jellyfin or Emby server, your Immich server if the wallpaper comes from an album there, TMDB (`api.themoviedb.org`, `image.tmdb.org`) if you add a key, and Google (`oauth2.googleapis.com`, `www.googleapis.com`, and `i.ytimg.com` for the videos' pictures) if you sign in to YouTube. Paired with Stremio Origin, Home+ talks to it on the TV itself (`127.0.0.1`, port 8765). With a TMDB key and Top Shelf Details enabled, Home+ sends IMDb IDs from Continue Watching and app recommendation titles to TMDB for genre, rating and synopsis. Stremio artwork comes from `images.metahub.space`; Jellyfin, Plex and Emby artwork comes from your server. Recommendation artwork comes from URLs supplied by the installed apps, so its hosts vary by app. To find a Jellyfin or Emby server, Home+ sends one broadcast on your local network (UDP port 7359), only when you start signing in to one.
- **Update checks:** a manual check, or an automatic check after you turn it on, reads Home+'s entry in the Homebrew Channel's app list from `repo.webosbrew.org`. It sends no account configuration and downloads no package.
- **Signing out:** Settings → Accounts signs out of Stremio, ends Home+'s session on your Jellyfin or Emby server, and ends its access to your YouTube account at Google. Plex lists Home+ under your account's **Authorized Devices**; remove it there to revoke its access. Google lists your YouTube app on [its security settings page](https://security.google.com/settings/security/permissions), where you can remove its access too.
- **YouTube:** Home+ uses YouTube API Services, so signing in to YouTube means you agree to [YouTube's Terms of Service](https://www.youtube.com/t/terms), and [Google's Privacy Policy](https://policies.google.com/privacy) applies. The videos' list is kept in memory only.
- **What's stored:** sign-ins, your layout and preferences, an Immich album's share link, and with [family profiles](#family-profiles) everyone's names and their own of these, in `/var/lib/homeplus/config.json`, the Top Shelf's pictures, so they show at once the next time, in `/var/lib/homeplus/images` (up to 64 MB), its last lists of titles, for the same reason, in `/var/lib/homeplus/top-shelf`, and your wallpaper, if you have one, in `/var/lib/homeplus/wallpaper.jpg` (another profile's are beside them, as `top-shelf-2` and `wallpaper-2.jpg`, and so are the profiles' own pictures, as `face-2.jpg`). All are readable only by root, and **Remove Home+** deletes them.
- **The local API:** the service runs as root and answers only on `127.0.0.1`. Every request needs a token the service writes into Home+'s app folder, and requests from web pages and other hosts are refused. Home+'s key filter in LG's compositor passes keys on with a token of its own, which is good for nothing else.
- **The keys page:** while the TV shows its QR code (Settings → Accounts → TMDB, Trakt, YouTube, Emby or Jellyfin's Enter Address on Phone, Add Profile or a profile's name, or Display & OLED → Wallpaper), the service also answers on your local network, on a port of its own, at a link with 128 random bits in it that only the TV shows. It takes TMDB's key, Trakt's Client ID (and an optional older app's Client Secret), your Google client's ID and secret, a manual Jellyfin server URL, or your Emby server's URL, user name and password, or, opened for a wallpaper, one picture or an Immich album's share link, or, for a profile, a name and a picture, nothing else, and closes once they're saved, when you close the QR code, or after 10 minutes. The page isn't encrypted, so someone listening in on your network could read what you type there, or see the picture you send. The picture is a new one your phone's browser makes from the one you chose: the photo's name, and what a camera writes into it (where and when it was taken), stay on the phone. Home+ sends the Emby password to the server whose URL you entered, and doesn't keep it.
- **The Control Center over other apps:** its glass is made from frames of the video, which only exist while it's open. They're kept in memory (`/tmp/homeplus-cc`), readable only by root, and deleted when it closes. Nothing is saved or sent anywhere. LG's compositor runs it from Home+'s app folder.

## Building from source

The launcher and the service are built with the webOS TV toolchain ([openlgtv/buildroot-nc4](https://github.com/openlgtv/buildroot-nc4)), which runs on Linux. The easiest route is Docker, which works on Linux and macOS, Intel or Apple Silicon. On Windows, use WSL 2 ([how](CONTRIBUTING.md#building)).

```sh
tools/docker-build.sh                  # -> dist/com.github.pbalazaar.homeplus_<version>_all.ipk
tools/install.sh <tv-ip>               # copy it to the TV over SSH, install, set up root, open it
tools/test.sh                          # run the tests (tools/test.sh all: every check there is)
```

Without Docker, unpack the toolchain, run its `relocate-sdk.sh`, then `WEBOS_SDK=/path/to/arm-webos-linux-gnueabi_sdk-buildroot tools/build-release.sh`. `tools/native-preview/run.sh` renders screenshots on a Linux desktop. It runs the real service against a stand-in for webOS, and the shots land in `preview/`.

Every push is built and tested by GitHub Actions. Pushing a `v*` tag does the same, and once everything has passed, publishes a release with the `.ipk` attached. To send a change, see [CONTRIBUTING.md](CONTRIBUTING.md); everyone here follows the [Code of Conduct](CODE_OF_CONDUCT.md). Report security problems privately, as [SECURITY.md](SECURITY.md) explains. What Home+ does for accessibility, and what it can't do yet, is in [ACCESSIBILITY.md](ACCESSIBILITY.md).

## Thanks

Thanks to [MoBluey](https://github.com/MoBluey) for contributing code and testing on an LG C4, [rp1231](https://github.com/rp1231) for the focused dock icon fix and the tile colours behind bare logos, [Leander250](https://github.com/Leander250) for the default Home and Top Shelf artwork fixes and the update notice that opens Homecraft, [mattokar](https://github.com/mattokar) for the LG C1 report, [richi69-riti](https://github.com/richi69-riti) for the LG C1 restart report, [idk123guy5-arch](https://github.com/idk123guy5-arch) for the LG QNED report, the black launch screen and the profile picture that stays, [Jukelyn](https://github.com/Jukelyn) for the LG UN9070 report, [Haxiboy](https://github.com/Haxiboy) for the Magic Remote pointer report, [aalarie](https://github.com/aalarie) for the Remove Home+ and Top Shelf artwork reports, [D3liverator](https://github.com/D3liverator) for the manual Jellyfin server request, [nplezka](https://github.com/nplezka) for the Emby and wallpaper requests, [iHaired](https://github.com/iHaired) for the Prime Video artwork report, [kattjevfel](https://github.com/kattjevfel) for the YouTube AdFree and Jellyfin playback report, [Dhalian](https://github.com/Dhalian) for the LG webOS 26 report, [dodert](https://github.com/dodert) for the inputs' row, its tests on an LG G4 and the report of devices behind a receiver, [ejfattouch](https://github.com/ejfattouch) for TV inputs as app tiles, [krankerwager](https://github.com/krankerwager) for the webOS 4 crash report and testing its fix on an LG UM7400, [CasperMcFadden95](https://github.com/CasperMcFadden95) for the Sort by Name request, and [Quaii](https://github.com/Quaii) for clearer German, the first row that stays in view, the Control Center that opens from the clock and the Accounts shortcut. Thanks to everyone who reports an issue, tests Home+ or helps improve it.

Home+ is free. If you'd like to buy me a coffee anyway, there's [Ko-fi](https://ko-fi.com/pbalazaar).

## How Home+ is built and tested

Home+ is designed by its author, who makes every decision about what it does and how it does it. Claude, an AI assistant, helps write its code and its documentation. Development checks have been run on the author's LG C3 (webOS 9.2.1, firmware 23.20.59); the individual pull requests record what was tried and what is still pending. The launcher is a native app and the service a native program, both written in C. On every change CI runs the service's tests, drives the Control Center's QML, and builds and checks the package. The launcher's screens are rendered and checked locally.

## How it works

One package holds three things: the launcher (C, SDL2 and OpenGL ES 2), a service in C that runs as root, and a boot script. The launcher talks to the service over a local HTTP API. [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) has the details: the pieces, the API and the folders.

`CLAUDE.md` holds development notes, including the webOS quirks found along the way. Who makes Home+, and how: [How Home+ is built and tested](#how-home-is-built-and-tested).

## License

Home+ is released under the [MIT License](LICENSE). The third-party code it includes keeps its own licence; see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md):
- the SDL 2.0.14 and Khronos/SGI/Mesa OpenGL headers;
- libjpeg-turbo's headers;
- cJSON;
- stb;
- OpenSSL 3;
- Mozilla's list of certificate authorities, as curl's maintainers extract it;
- the Inter font.
