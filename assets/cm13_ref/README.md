# CyanogenMod 13.0 / Material 1 UI References

Source assets and reference XMLs used by `tools/gen_ui_assets.py` and the
`src/ui/` design. All files are Apache License 2.0.

- `colors_material.xml`, `sysui_*.xml`, `settings_*.xml`, `deskclock_colors.xml`,
  `calc_color.xml`, `calc_styles.xml`, `fm_colors.xml` — palette references from
  LineageOS `cm-13.0` (`frameworks/base`, `Settings`, `DeskClock`, `Calculator`,
  `FMRadio`).
- `anim/*.xml` — activity/task transition curves from LineageOS `cm-13.0`
  (`frameworks/base/core/res/res/anim/`).
- `Roboto-*.ttf` — Google Roboto fonts.
- `icons/ic_launcher_*.png`, `icons/*.xml` — CyanogenMod 13.0 launcher icons and
  vector drawables.
- `icons/svg/*.svg` — Material Design Icons 3.0.1 SVGs rasterized to packed A4.

Regenerate `src/ui/ui_assets.{h,c}` with:

```sh
python3 tools/gen_ui_assets.py
```
