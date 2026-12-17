# Embedded UI font

The 16px LVGL cell contains Noto Sans Mono CJK SC Regular 2.004,
rasterized at 13px with a shared baseline at row 12. ASCII advances by 8px;
CJK advances by 16px. Both the status title and clock use this font, so
the clock's colon and blank occupy identical cells during blinking.

Source: https://github.com/notofonts/noto-cjk/blob/main/Sans/Mono/NotoSansMonoCJKsc-Regular.otf

Source SHA-256: `ec04cc376b34887cedbdf84074e2e226ed2761eeabdcb9173fc1dd7bfd153ef7`

Copyright © 2014–2021 Adobe (http://www.adobe.com/).
Licensed under SIL Open Font License 1.1; see `font_cn16.LICENSE.txt`.

Regenerate from the ESP32 directory with Pillow and fonttools installed:

```sh
python3 tools/build_font_cn16.py --font /path/to/NotoSansMonoCJKsc-Regular.otf \
  --cn-size 13 --ascii-size 13 --baseline 12 --fallback-existing
```

The existing codepoint index remains intact: 8,293 non-ASCII and 95 ASCII
characters, 283,498 bytes total. 85 uncommon symbols unavailable in the source
or too tall for the cell keep their previous bitmaps. Common Chinese, kana,
ASCII and everyday punctuation use the new baseline. Font data stays in Flash.
