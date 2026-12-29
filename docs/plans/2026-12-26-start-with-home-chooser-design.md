# A quicker start with Home Chooser

The owner's decision of 2026-12-26 ("Try faster startup too"), on what the performance work left open
([Starting up](2026-12-25-performance-design.md#starting-up)): with Home Chooser installed, Home+ is on screen 49 to 56 s
after the C3 is turned on, and some 20 of those seconds it could be there already. It's a change of its own, on top of that
work: it leans on last time's lists being kept.

## What happens now

As a TV starts it opens LG's home. On webOS 6 to 9 Home Chooser then gets its own things ready (its key filter, and its gate:
a program mounted over LG's home, which opens the launcher that was chosen), closes LG's home once, and webOS, with nothing in
front, starts LG's home again, which is the gate by then. On the C3 that ends 20 to 27 s after Home+'s service is up. Home+
used to open itself at once; since 0.26.0 it leaves all of it to Home Chooser when that's installed, and waits too.

## What changes

Home+'s service opens Home+ over LG's home as the TV starts, where Home Chooser is going to do the same later:

- **Only if Home+ is the launcher chosen.** Home Chooser keeps the choice in a file, `/var/lib/webosbrew/homechooser/home` (an
  app's id), and `homekey` beside it while its redirect is on: the gate itself goes by those two. Another launcher chosen,
  LG's home, none, or the redirect off: Home+ does nothing, as now. Home Chooser says its files are its own business and may
  change. If they do, Home+ finds no choice and waits as it does now. (What it offers to others, `getInfo`, answers only a
  launcher's own window, and the TV's own record of the home app can be lost early in a start-up, by its notes.)
- **Only on webOS 6 to 9**, where the gate is. On 5 Home Chooser opens nothing as the TV starts, and on 10 and later it has no
  gate: what comes up there is by the TV's own record of the home app, which Home Chooser keeps right.
- **Only over LG's home.** A TV that starts on an input or on Live TV stays there, as with Home Chooser: its gate runs only
  where LG's home would have come up.
- **Not over an app that's on its way.** LG's home stays in front until an app picked there has its window, so for some seconds
  Home+ would have gone over it. webOS says when it opens an app: Home+ waits for that one, 10 s at most, and opens only if LG's
  home is in front all the same. What was picked before Home+'s service was up isn't known to it, so in those seconds Home+ can
  still go over it, as it always has on TVs without Home Chooser. (The logs don't say how long LG's home was on screen by then.)
- **Not while the TV is off.** Turned off again before Home+ could open, it isn't starting any more, and what's in front once it's
  back on is left to Home Chooser. (A TV that isn't quite on yet as Home+'s service hears of it first is waited for.)
- **Once.** The first time LG's home is in front within two minutes of the boot script's `startup` call, Home+ is launched, whether that
  works or not. If it doesn't, Home Chooser opens Home+ 20 s later, as now. Nothing is tried again, so nothing can go round.

Home Chooser needs nothing for it. With Home+ in front it closes LG's home, which is behind it by then, looks 20 s later what's
in front, finds Home+ and launches nothing (`watcher/gate.c`, its log: "in front after the stock Home close; nothing launched").
Until its gate is there the Home button opens LG's home, as it does now. Its message "Your new home will start shortly" still comes,
most likely over Home+ by then. And should Home Chooser give up in a start-up (it can't read a file of LG's, say), LG's home stays the
home screen, where Home+ was opened once all the same: it's still the launcher that was chosen.

There's no setting: the choice in Home Chooser is the setting.

## What an earlier start meets

At 28 s the TV's network may not be up, nor its clock set. The C3's logs have a start-up with neither at 40 s, and four of 35 where
the clock still said 2023 as the boot script ran. What went wrong then is put right in the performance work, as TVs without Home
Chooser meet it too:

- **Lists** come from last time's file, and are asked for again every 10 s for two minutes (`kept.c`; this was there). Since
  2026-12-27 that goes on after them, less often, as long as someone has wanted the list in the last ten minutes: after a power cut
  the C3's Wi-Fi was up 156 s into the start, 0.7 s after the last try.
- **A picture that couldn't be had** stayed away until its list changed. Now the launcher asks for it again by itself, 2 s later and
  then after twice as long each time (64 s at most). Until it's in, what stands in for it stays.
- **The clock** was looked at each minute, by the clock itself, so a wrong time could stay for one more minute after it was
  set. Until it's set, it's looked at each second.
- **The pictures kept on the disk** are dated as they're shown, and the oldest go first. Dated 2023, the ones just shown would
  have gone first: a picture is never dated back now.

Played with both programs on a computer (their clock at 2023, the titles' server not there): last time's titles were on screen
without waiting for the server, and in the capture 1.6 s after the server was there and the clock was set, the time was right and the
picture on screen (asked for 0.8 s after the server was there, at the next of the launcher's tries).

## Told by the TV

`/var/lib/webosbrew/homeplus-boots.log` gets one more line a start-up, "Home+ in front", with the seconds since power-on, whoever opened
Home+. So a start-up can be compared with the ones before without a stopwatch.

## What came of it

On the C3 on 2026-12-26, with Home Chooser 0.3.0 and Home+ as its choice, one start each (seconds after power-on):

| | 0.33.0 | Now |
|---|---|---|
| Home+'s service is up, with LG's home in front | 28 | 25 |
| Home+ is in front | 54 | 26 |

Home+ was launched 0.2 s after its service saw LG's home, and was in front 0.6 s later. Home Chooser closed LG's home 16 s after
that, and 20 s later its log says "in front after the stock Home close; nothing launched". Home+ was opened once and stayed. (The
service's own start differs by a second or two from one power-on to the next: 25.5 to 29.4 s in the logs before.)

Not tried on a TV: an app picked on LG's home as the TV starts, another launcher chosen, a TV that starts on an input.
