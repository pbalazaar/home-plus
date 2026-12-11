# Translating Home+

Home+ ships with fifteen languages besides English, each as one JSON file under `native/assets/locales/<tag>.json`. English is the key for every text, and any text a file leaves out falls back to English.

Every language starts as a **draft** (`"status": "draft"`): nobody has read it on a TV as a native speaker yet. **Automatic** follows the TV's menu language only for **checked** languages; a draft is offered once if the TV is set to it, and can always be picked in **Settings → General → Language**.

## Report a wrong line

You don't need to edit JSON or build anything to fix a line:

- Open a **[Translation correction](https://github.com/pbalazaar/home-plus/issues/new?template=translation.yml)** issue, or
- While using a draft on your TV, open **Settings → General → Language → Report a Wrong Line** and scan the QR code with your phone (the language and your Home+ version are filled in automatically).

Say which screen or row it appeared on, what it says now, and how it should read.

## Edit a language file

Each file is `native/assets/locales/<tag>.json`:

```json
{
  "name": "Deutsch",
  "status": "draft",
  "tmdb": "de-DE",
  "strings": {
    "Home Button": "Home-Taste",
    "Sign Out of %s?": "Von %s abmelden?"
  }
}
```

- `name`: the language's own name for itself, as shown in Settings (`Deutsch`, `Italiano`, `简体中文`).
- `status`: `"draft"` or `"checked"`.
- `tmdb`: the `<language>-<REGION>` tag sent to TMDB for localized titles, synopses and logos (for example `"de-DE"`, `"pt-BR"`, `"zh-TW"`).
- `strings`: English key → translation. Every file is capped at 512 KB, and each translation at 2,000 bytes.

### Wording rules

- **Sound like the TV's own menus.** Use LG's own words in your language for LG features: Home, Settings, Input, Quick Settings, Picture Mode, Sound Output, Sleep Timer, Screen Off, Energy Saving, and the picture and sound modes.
- **Use Apple's words for tvOS concepts.** Use Apple's terminology and form of address (formal or informal "you", as tvOS and iOS use in your language today) for Control Center, Top Shelf, Continue Watching, Recents, Reduce Motion, Reduce Transparency, Accessibility, and App Tiles' looks (Default, Dark, Clear, Tinted).
- **Keep names in English:** Home+, Stremio, Stremio Origin, Trakt, Jellyfin, Plex, Emby, YouTube, TMDB, JustWatch, HyperHDR, PicCap, Home Chooser, Homebrew Channel, LG Input Hook, GitHub, Google, HDMI, ARC, eARC, HGIG, Bluetooth, Dolby names, OLED, and the remote's OK. Use your language's usual menu word for Wi-Fi (for example `WLAN` in German).
- **Use your language's capitalisation and punctuation.** Don't copy English Title Case. Use your language's quotation marks, apostrophes, and spacing before `:` or `?`. Keep `…` where the English uses it, and `·` between joined pieces.
- **Keep placeholders intact.** A translation must have the exact same placeholders (`%s`, `%d`) in the same order, or all of them numbered (`%2$s`, `%1$d`) with every number used when word order changes. Never translate what a placeholder represents, and phrase sentences so an app or title name doesn't need grammatical inflection.
- **No more line breaks than the English.** Keep `\n` where the English separates paragraphs or sentences; fewer line breaks are fine because sheet text wraps automatically.
- **No plural rules.** Home+ doesn't select plural forms by number. For pairs like `%d hour ago` / `%d hours ago`, use a wording or standard abbreviation that reads naturally for any number.
- **Errors after a colon.** Lower-case fragments like `the TV didn’t answer` appear after a colon (`Couldn’t delete it: ...`); phrase them so they read naturally there.
- **Fit one-line places.** Row names, values, descriptions, titles, buttons and sidebar names don't wrap and aren't shrunk to fit. CI measures every translation with the launcher's own layout and rejects any that overflow.

### Key terms across the fifteen languages

These are the core terms used in the current drafts (native speakers: corrections are welcome).

| Tag | Language | Address | Home Button | LG Home | Settings | Inputs | Quick Settings | Control Center | Top Shelf | Continue Watching | Recents | Draft |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| `ca` | Català | tu | Botó d’inici | Inici d’LG | Configuració | Entrades | Configuració ràpida d’LG | Centre de control | Fila superior | Continua mirant | Recents | Esborrany |
| `cs` | Čeština | vy | Tlačítko Domů | Domovská obrazovka LG | Nastavení | Vstupy | Rychlé nastavení LG | Ovládací centrum | Horní přihrádka | Pokračovat ve sledování | Poslední | Koncept |
| `de` | Deutsch | du | Home-Taste | LG-Startseite | Einstellungen | Eingänge | LG-Schnelleinstellungen | Kontrollzentrum | Top Shelf | Weiterschauen | Letzte Apps | Entwurf |
| `es` | Español | tú | Botón Inicio | Inicio de LG | Configuración | Entradas | Configuración rápida | Centro de control | Barra superior | Seguir viendo | Recientes | Borrador |
| `fr` | Français | vous | Bouton Accueil | Accueil LG | Paramètres | Entrées | Paramètres rapides LG | Centre de contrôle | À ne pas manquer | Continuer à regarder | Récents | Brouillon |
| `hu` | Magyar | ön | Kezdőlap gomb | LG kezdőképernyő | Beállítások | Bemenetek | LG Gyorsbeállítások | Vezérlőközpont | Felső polc | Továbbnézés | Legutóbbiak | Vázlat |
| `it` | Italiano | tu | Pulsante Home | Home LG | Impostazioni | Ingressi | Impostazioni rapide LG | Centro di Controllo | Top Shelf | Continua a guardare | Recenti | Bozza |
| `nl` | Nederlands | je | Home-knop | LG Home | Instellingen | Ingangen | Snelle instellingen (LG) | Bedieningspaneel | Uitgelicht | Kijk verder | Recent | Concept |
| `pl` | Polski | ty | Przycisk Strona główna | Ekran główny LG | Ustawienia | Wejścia | Szybkie ustawienia LG | Centrum sterowania | Górna półka | Oglądaj dalej | Ostatnie | Szkic |
| `pt-BR` | Português (Brasil) | você | Botão Home | Tela Inicial da LG | Configurações | Entradas | Configurações Rápidas | Central de Controle | Prateleira Superior | Continue Assistindo | Recentes | Rascunho |
| `ru` | Русский | вы | Кнопка «Домой» | Главный экран LG | Настройки | Входы | Быстрые настройки LG | Пункт управления | Верхняя строка | Продолжить просмотр | Недавние | Черновик |
| `sv` | Svenska | du | Hemknapp | LG:s hemskärm | Inställningar | Ingångar | LG:s snabbinställningar | Kontrollcenter | Topphyllan | Fortsätt titta | Senaste | Utkast |
| `vi` | Tiếng Việt | bạn | Nút Home | Màn hình chính LG | Cài đặt | Đầu vào | Cài đặt nhanh LG | Trung tâm điều khiển | Hàng trên | Tiếp tục xem | Gần đây | Bản nháp |
| `zh-Hans` | 简体中文 | 你 | 主页按钮 | LG 主页 | 设置 | 输入 | LG 快速设置 | 控制中心 | 推荐项目 | 继续观看 | 最近使用 | 草稿 |
| `zh-Hant` | 繁體中文 | 你 | 首頁按鈕 | LG 首頁 | 設定 | 輸入 | LG 快速設定 | 控制中心 | 推薦項目 | 繼續觀看 | 最近使用 | 草稿 |

## Check your translation

Run the validation and width checks locally before opening a pull request:

```sh
node tools/locales.mjs check        # syntax, placeholders, line counts, missing or stale entries
tools/test.sh native                # measures every translation against native/test/text-places.tsv
```

To inspect every screen visually in your language (without a TV, using Docker on macOS/Linux):

```sh
HOMEPLUS_PREVIEW_LANGUAGE=de HOMEPLUS_PREVIEW_OUT=build/screens-de tools/test.sh screens
```

The rendered screenshots land in `build/screens-de/` (don't commit them). Check them for cut-off labels, awkward wraps, or inconsistent wording.

## Mark a draft as checked

A language becomes `"status": "checked"` once a native speaker has reviewed every screen in it — on a TV or through the desktop preview screenshots — and fixed anything awkward or wrong.

In a pull request:
1. Change `"status": "draft"` to `"status": "checked"` in `native/assets/locales/<tag>.json`.
2. Add `"checkedBy"` (your GitHub handle) and `"checkedVersion"` (the Home+ version you reviewed) beside `"status"`, and mention in the pull request whether you reviewed it on a TV or in preview screenshots.

Once merged, **Automatic** will follow the TV's menu language to it automatically.

## Add a new language

1. Run `node tools/locales.mjs collect --json` to get the full list of current English texts.
2. Create `native/assets/locales/<tag>.json` using the language's BCP 47 tag (`de`, `pt-BR`, `zh-Hans`, etc.), with `"status": "draft"` and a valid `"tmdb"` tag (`<lang>-<REGION>`).
3. Run `node tools/locales.mjs check`, `tools/test.sh native`, and a visual screen pass with `HOMEPLUS_PREVIEW_LANGUAGE=<tag>`.
4. Add a row to the table above and open a pull request.

**Limits today:** right-to-left scripts aren't supported yet (the layout isn't mirrored), and scripts outside Inter (Latin, Latin Extended, Vietnamese, Cyrillic, Greek) rely on the TV's system fallback fonts.
