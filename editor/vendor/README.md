# Third-party sources

Pinned, trimmed copies built as `editor_vendor::<name>` with warnings off. Upstream license files
are kept beside each library. No upstream source file is modified.

| Name | Upstream | Version | License |
| --- | --- | --- | --- |
| imgui | https://github.com/ocornut/imgui | v1.92.9b-docking (b48d1afbe8ee) | MIT |
| freetype | https://github.com/freetype/freetype | VER-2-14-3 (0a0221a1347e) | FreeType License or GPL-2.0 |
| imguizmo | https://github.com/CedricGuillemet/ImGuizmo | 5b473bc30438 | MIT |
| imnodes | https://github.com/Nelarius/imnodes | 2d0c280b07b2 | MIT |
| implot | GitHub; URL in the header of `implot/implot.cpp` | v1.1 (819f20063945) | MIT |
| nfd | https://github.com/btzy/nativefiledialog-extended | v1.4.1 (65b2f070a0fc) | zlib |
| icons | https://github.com/juliettef/IconFontCppHeaders | 210b5a399a64 | zlib |
| doctest | https://github.com/doctest/doctest | v2.5.3 (2d0a9359a60c) | MIT |

## Trimmed parts

- imgui: only the core files, `misc/cpp` and `misc/freetype`. No backends, examples, docs, fonts or
  debugger helpers.
- freetype: `include/` and the `autofit`, `base`, `cff`, `psaux`, `pshinter`, `psnames`, `raster`,
  `sfnt`, `smooth` and `truetype` directories of `src/`, plus the license texts. No other font
  drivers, renderers or decompressors, and no upstream build files.
- imguizmo: `ImGuizmo.h` and `ImGuizmo.cpp`.
- imnodes: the library files. No examples.
- implot: the library and demo files. No examples.
- nfd: the public C and C++ headers and the Windows and portal sources. No GTK, Cocoa, SDL or GLFW
  parts.
- icons: `IconsLucide.h`.
- doctest: the single release header `doctest/doctest.h`.

## Local configuration

These directories are ours and select build options without touching upstream files.

- `imgui_config/editor_imconfig.h`: the `IMGUI_USER_CONFIG` header.
- `freetype_config/`: replaces the FreeType option and module lists through
  `FT_CONFIG_OPTIONS_H` and `FT_CONFIG_MODULES_H`, turning LZW and zlib off.

## Fonts in `assets/fonts`

| File | Upstream | Version | License file |
| --- | --- | --- | --- |
| Inter-Regular.ttf, Inter-SemiBold.ttf | https://github.com/rsms/inter | v4.1, `extras/ttf` | Inter-LICENSE.txt |
| JetBrainsMono-Regular.ttf | https://github.com/JetBrains/JetBrainsMono | v2.304 | JetBrainsMono-OFL.txt |
| lucide.ttf | https://github.com/lucide-icons/lucide | 1.17.0 font release | lucide-LICENSE.txt |

`lucide.ttf` and `icons/IconsLucide.h` must be updated together: every codepoint the header defines
has to exist in the font under the same icon or one of its aliases.
