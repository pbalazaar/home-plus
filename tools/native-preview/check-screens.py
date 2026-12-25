"""Checks the launcher's preview shots: every scene run.sh renders was saved, at 1920x1080, isn't
blank, and (but for the home screen) isn't the home screen again, which would mean the keys did nothing.
   python3 tools/native-preview/check-screens.py <folder run.sh saved them in>
"""
import os
import re
import sys
from pathlib import Path

from PIL import Image, ImageChops, ImageFilter, ImageOps, ImageStat

out = Path(sys.argv[1])
run = (Path(__file__).parent / 'run.sh').read_text()
# those of a whole run: at the start of a line, or in the functions it calls for the inputs' row and for an album's
# wallpaper (the others that are further in are of one workflow alone)
scenes = re.findall(r'^shot ([\w-]+) ', run, re.M)
scenes += re.findall(r'^  shot ([\w-]+) ', run[run.index('\ninputs_row() {'):run.index('\ncase "${HOMEPLUS_PREVIEW_SCENE')], re.M)
problems, home = [], None
# the wallpaper the scenes were given (run.sh's ASSETS, make-assets.py), and the part of the screen where nothing is
# drawn over the Top Shelf's picture: right of the left scrim, above the bottom one, under the clock. A picture
# there is at 80% on black (home.h: BACKDROP_IMAGE_OPACITY). Below the first row the wallpaper is behind the apps,
# dimmed as the blurred picture there was (BLUR_DIM: 116 of 255 in all), and nothing is drawn over it above them:
# all of that, and the upper rim of its sun (make-assets.py), which shows above the tiles and tells a sharp
# picture from a blurred one (blurred, about a fifth of that box is off; the rest of the sky hardly changes).
WALLPAPER = Path(os.environ.get('TMPDIR') or '/tmp') / 'homeplus-native-preview' / 'wallpaper.jpg'
CLEAR = (1200, 130, 1850, 570)
ABOVE_GRID = (60, 30, 1860, 335)
SUN_RIM = (1470, 270, 1650, 340)
# ...and in Clear a tile is glass over it: the left edge of some tiles out of focus, clear of their logos (the
# first, third and fifth of the first row, the first and last of the second)
GLASS = [(103 + 298 * col, 364 + 230 * row, 151 + 298 * col, 486 + 230 * row) for col, row in ((0, 0), (2, 0), (4, 0), (0, 1), (5, 1))]


def off_wallpaper(shot, box=CLEAR, strength=0.8, picture=WALLPAPER):
    """The share of that part of the shot that isn't the wallpaper (None: no wallpaper to compare with). One of another
    size or shape than the screen's covers it, cut around its middle."""
    if not picture.exists():
        return None
    want = ImageOps.fit(Image.open(picture).convert('RGB'), (1920, 1080)).crop(box).point(lambda v: v * strength)
    diff = ImageChops.difference(shot.crop(box), want).convert('L').histogram()
    return sum(diff[17:]) / sum(diff)


def glass_off_wallpaper(shot):
    """The tiles' glass (GLASS) whose colour isn't the wallpaper's behind it, blurred, dimmed as the picture behind
    the apps is and darkened by the glass itself (to between 0.6 and 1 of that: 0.8, measured). Over a title's
    picture in its place, each is well under half."""
    soft = Image.open(WALLPAPER).convert('RGB').filter(ImageFilter.GaussianBlur(20))
    off = []
    for box in GLASS:
        want = [v * 116 / 255 for v in ImageStat.Stat(soft.crop(box)).mean]
        got = ImageStat.Stat(shot.crop(box)).mean
        if any(w >= 20 and not 0.6 <= g / w <= 1 for w, g in zip(want, got)):
            off.append(box)
    return off


for name in scenes:
    path = out / f'native-{name}.png'
    if not path.exists():
        problems.append(f'{name}: no screenshot')
        continue
    img = Image.open(path).convert('RGB')
    if img.size != (1920, 1080):
        problems.append(f'{name}: {img.size[0]}x{img.size[1]}, not 1920x1080')
        continue
    if ImageStat.Stat(img.convert('L')).stddev[0] < 8:
        problems.append(f'{name}: blank')
    if name == 'provider-details-enabled' and (out / 'native-provider-details-off.png').exists():
        # The same app stays selected. Enabling details must replace its plain card with metadata.
        area = (60, 180, 960, 665)
        plain = Image.open(out / 'native-provider-details-off.png').convert('RGB').crop(area)
        diff = ImageChops.difference(img.crop(area), plain).convert('L').histogram()
        if sum(diff[17:]) / sum(diff) < 0.005:
            problems.append(f'{name}: the shelf stayed plain after enabling details')
    if name in ('stremio-details', 'stremio-details-compact', 'stremio-details-off'):
        # A card with a synopsis and the same card without one share a footer.
        # Sample the filled end of the progress bar and the second (active) dot.
        for part, x, y in [('progress', 104, 655), ('dots', 116, 734)]:
            if min(img.getpixel((x, y))) < 185:
                problems.append(f'{name}: {part} moved from its fixed position')
    if name == 'signin-plex':
        # the QR code's middle, on its white card: dark modules (Plex sends white ones on transparency)
        card = img.convert('L').crop((820, 360, 1100, 640)).histogram()
        if sum(card[:80]) / sum(card) < 0.2:
            problems.append(f'{name}: the QR code has no dark modules')
    if name == 'about-edge':
        # the focus on the last row on show, with more rows below: a row at the list's edge dims as a sign of
        # those, but not the one in focus, whose white would be grey and its words too pale to read
        row = img.convert('L').crop((1300, 755, 1640, 827)).histogram()
        white = sum(row[230:]) / sum(row)
        if white < 0.9:
            problems.append(f'{name}: the row in focus is dimmed at the list\'s edge ({white:.0%} of it white)')
    if name in ('about-github', 'signin-emby', 'wallpaper-phone', 'about-report', 'language-report'):
        # the service's QR code on the sheet's white card: the card's middle is dark modules and light ones,
        # about half each (a picture that never came leaves the card white; with no sheet, it's the dark glass)
        box = (840, 452, 1080, 692) if name in ('about-github', 'signin-emby', 'wallpaper-phone') else (840, 473, 1080, 713)
        card = img.convert('L').crop(box).histogram()
        dark, light = sum(card[:80]) / sum(card), sum(card[200:]) / sum(card)
        if dark < 0.3 or light < 0.3:
            problems.append(f'{name}: no QR code on its card ({dark:.0%} dark, {light:.0%} light)')
    if name == 'wallpaper-from-app' and (out / 'native-wallpaper-row.png').exists():
        # asked for from the Settings over another app, Home+ opens on Display & OLED with the focus on Wallpaper:
        # its rows are as they are with the keys taken there (wallpaper-row)
        rows = (660, 280, 1720, 810)
        diff = ImageChops.difference(img.crop(rows), Image.open(out / 'native-wallpaper-row.png').convert('RGB').crop(rows)).convert('L').histogram()
        if sum(diff[17:]) / sum(diff) > 0.01:
            problems.append(f'{name}: Settings isn\'t open on its Wallpaper row ({sum(diff[17:]) / sum(diff):.1%} of the rows differ from wallpaper-row)')
    if name in ('wallpaper-saved', 'wallpaper-album-saved'):
        # a phone sent the picture while its QR code was on show: the sheet has gone (where the code's white card
        # was, Settings' rows on their dark glass). Only the card's top: with the Inputs Row below it, the list scrolls
        # and the Wallpaper row in focus, white, is under the card's lower part
        card = img.convert('L').crop((840, 452, 1080, 595)).histogram()
        if sum(card[200:]) / sum(card) > 0.2:
            problems.append(f'{name}: the QR code is still on show after the picture came')
    if name in ('wallpaper', 'wallpaper-artless', 'wallpaper-trending'):
        # behind an app with nothing of its own, the wallpaper, and no big tile over it (Netflix with no key for
        # TMDB, YouTube with one); with Apps Without Artwork on Trending Now, what's trending instead
        off = off_wallpaper(img)
        if off is None:
            problems.append(f'{name}: nothing to compare with (no {WALLPAPER})')
        elif name == 'wallpaper-trending' and off < 0.5:
            problems.append(f'{name}: the wallpaper is behind the app, not what\'s trending')
        elif name != 'wallpaper-trending' and off > 0.02:
            problems.append(f'{name}: {off:.0%} of the Top Shelf\'s picture isn\'t the wallpaper')
    if name == 'wallpaper-album':
        # Next Picture brought another photo of the album: a 4:3 one, cut to the screen, and light enough to show the
        # shade behind the clock (so from below that)
        off = off_wallpaper(img, box=(1200, 280, 1850, 570), picture=WALLPAPER.with_name('album-coast.jpg'))
        if off is None or off > 0.02:
            problems.append(f'{name}: the wallpaper isn\'t the album\'s next photo ({"no picture" if off is None else f"{off:.0%} is off"})')
    if name in ('wallpaper-grid', 'wallpaper-grid-clear', 'scrolled'):
        # below the first row, the wallpaper behind the apps, dimmed and sharp (its tiles opaque, or in Clear);
        # with no wallpaper (scrolled), the Top Shelf's picture, blurred, as before
        off, rim = off_wallpaper(img, ABOVE_GRID, 116 / 255), off_wallpaper(img, SUN_RIM, 116 / 255)
        if off is None:
            problems.append(f'{name}: nothing to compare with (no {WALLPAPER})')
        elif name == 'scrolled' and rim < 0.5:
            problems.append(f'{name}: the wallpaper is behind the apps, and there\'s none')
        elif name != 'scrolled' and off > 0.02:
            problems.append(f'{name}: {off:.0%} of what\'s above the apps isn\'t the wallpaper')
        elif name != 'scrolled' and rim > 0.02:
            problems.append(f'{name}: the wallpaper behind the apps isn\'t sharp ({rim:.0%} of its sun\'s rim is off)')
        elif name == 'wallpaper-grid-clear' and glass_off_wallpaper(img):
            problems.append(f'{name}: the glass of {len(glass_off_wallpaper(img))} of {len(GLASS)} tiles hasn\'t the wallpaper behind it')
    if name in ('settings-key-row', 'settings-key-back', 'input-key-row', 'input-key-back') and (out / 'native-scrolled.png').exists():
        # the remote's Settings key, and its Input key, with the focus below the first row, where the home screen
        # has scrolled the clock away: the Control Center (the Input key's: its inputs alone) is over the rows (the
        # top right isn't the rows alone, as in scrolled, the scene before the key), and closed with Back, the tile
        # the key was pressed on is in focus again: around it the screen is as in scrolled. Left on the clock, the
        # focus was on no tile (a third of that box is off).
        opened = name.endswith('-row')
        box = (1440, 120, 1890, 680) if opened else (350, 545, 680, 800)
        diff = ImageChops.difference(img.crop(box), Image.open(out / 'native-scrolled.png').convert('RGB').crop(box)).convert('L').histogram()
        off = sum(diff[17:]) / sum(diff)
        if opened and off < 0.1:
            problems.append(f'{name}: no Control Center over the rows (only {off:.0%} of its place differs from scrolled)')
        elif not opened and off > 0.05:
            problems.append(f'{name}: the tile the key was pressed on isn\'t in focus again ({off:.0%} around it differs from scrolled)')
    if name == 'youtube-signin':
        # Google's code (3-3-4 letters) is wider than a sheet: the sheet grows, so the code keeps clear of the
        # ends of the Cancel button below it (white on the dark glass, both)
        lit = img.convert('L').point(lambda v: 255 if v > 200 else 0)
        code, cancel = lit.crop((0, 540, 1920, 600)).getbbox(), lit.crop((0, 690, 1920, 700)).getbbox()
        if not code or not cancel or min(code[0] - cancel[0], cancel[2] - code[2]) < 24:
            problems.append(f'{name}: the code has no room around it (code {code}, Cancel {cancel})')
    if name in ('wallpaper-album-next', 'wallpaper-album-away'):
        # Next Picture says how it went, in a toast at the bottom: white words, over tiles the sheet has dimmed
        words = img.convert('L').crop((800, 950, 1120, 1015)).histogram()
        if sum(words[200:]) / sum(words) < 0.02:
            problems.append(f'{name}: no toast says how it went ({sum(words[200:]) / sum(words):.1%} of its place is white)')
    if name == 'trakt-expired' and (out / 'native-topbar.png').exists():
        # the code ran out: where its sheet was (trakt-signin), the home screen is as it was before Settings was opened
        # (topbar, with the focus on the clock), and a toast at the bottom says why
        def off_topbar(box):
            was = Image.open(out / 'native-topbar.png').convert('RGB').crop(box)
            diff = ImageChops.difference(img.crop(box), was).convert('L').histogram()
            return sum(diff[17:]) / sum(diff)
        sheet, toast = off_topbar((520, 355, 1400, 725)), off_topbar((800, 950, 1120, 1015))
        if sheet > 0.02:
            problems.append(f'{name}: the code is still on show after it ran out ({sheet:.0%} of its place differs from topbar)')
        if toast < 0.2:
            problems.append(f'{name}: no toast says that the code ran out ({toast:.0%} of its place differs from topbar)')
    if name == 'back-later' and (out / 'native-back-home.png').exists():
        # its render targets let go while it was away, and made again for the first frame back: the home
        # screen draws as it does after a moment away (back-home)
        diff = ImageChops.difference(img, Image.open(out / 'native-back-home.png').convert('RGB')).convert('L').histogram()
        if sum(diff[17:]) / sum(diff) >= 0.005:
            problems.append(f'{name}: not as back-home is ({sum(diff[17:]) / sum(diff):.2%} of its pixels differ)')
    if name in ('large-recents', 'xl-recents', 'recents-no-tips') and (out / 'native-recents.png').exists():
        # under Recents' cards, what the keys do ("OK opens · Up closes", 26 px): with Large Text it's 29 px,
        # then 32, so a ninth and two ninths wider; with On-screen tips off it isn't there
        def hint(shot):
            box = shot.convert('L').crop((500, 725, 1420, 830)).point(lambda v: 255 if v > 150 else 0).getbbox()
            return box[2] - box[0] if box else 0
        usual, here = hint(Image.open(out / 'native-recents.png')), hint(img)
        grows = {'large-recents': 1.08, 'xl-recents': 1.18}.get(name)
        if not usual:
            problems.append(f'{name}: nothing to compare with (recents has no hint under its cards)')
        elif grows and here < usual * grows:
            problems.append(f'{name}: the hint under the cards is {here} px wide, {usual} px at the usual size: Large Text didn\'t reach it')
        elif not grows and here:
            problems.append(f'{name}: the hint is still under the cards with On-screen tips off')
    if name == 'home':
        home = img
    elif home is not None:
        # the share of pixels that visibly changed: the smallest scene (move-hint, a hint pill and an
        # outline) changes about 0.5%, the clock ticking over about 0.01%
        diff = ImageChops.difference(img, home).convert('L').histogram()
        if sum(diff[17:]) / sum(diff) < 0.001:
            problems.append(f'{name}: the same as the home screen (did the keys reach the launcher?)')

if problems:
    sys.exit('\n'.join(f'  ✗ {p}' for p in problems))
print(f'{len(scenes)} screens: ok')
