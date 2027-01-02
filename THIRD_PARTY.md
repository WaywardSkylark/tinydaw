# Third-party components

tinydaw itself is MIT (see LICENSE). It uses and, in the Windows zip, ships the
following. Nothing here changes tinydaw's licence: the LGPL libraries are linked
dynamically, and eSpeak NG is shipped as a separate program.

| Component | Licence | How it is used |
|---|---|---|
| SDL2 | zlib | Linked (dynamically on Windows) |
| SDL2_ttf | zlib | Linked |
| libsndfile | LGPL-2.1 | **Dynamically** linked; a DLL in the Windows zip |
| libsamplerate | BSD-2-Clause | Linked |
| alsa-lib | LGPL-2.1 | Dynamically linked, Linux only |
| DejaVu fonts | Bitstream Vera licence | Bundled font files |
| CLAP headers (`third_party/clap`) | MIT | Header-only, plugin format |
| VST3 C API (`third_party/vst3`) | BSD-style (Steinberg) | Header-only, plugin format |
| WORLD (`third_party/world`) | BSD-style (M. Morise) | Compiled in, used by the Singer |
| eSpeak NG | GPL-3 | **Separate executable** in its own folder in the Windows zip (aggregation, not linking) |

The Windows zip also carries the transitive DLL dependencies of the above as
packaged by MSYS2 (FLAC, ogg, vorbis, opus, mpg123, lame, freetype, harfbuzz,
glib, pcre2, png, zlib, iconv, intl, brotli, bz2, expat, libc++, libwinpthread).
Their licences are included with the zip.

If you distribute a build that **statically** links libsndfile or alsa-lib, or
that **links** eSpeak NG into the binary, the LGPL/GPL obligations above become
yours to satisfy.
