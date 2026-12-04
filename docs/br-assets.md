# Black Russia `common.bpc`, mesh and texture assets

Ariane mounts the Black Russia asset layout during startup when it finds one of:

- `common.bpc`
- `zip/common.bpc`
- `custom/zip/common.bpc`

The implementation lives in `tools/euryopa/brassets` and is split into independent layers.

## Container layer

`BpcArchive` is a bounded, read-only ZIP/ZIP64 reader. It supports Store and raw Deflate, verifies CRC-32, rejects encrypted/unsupported entries, checks every offset and size before allocation, and caps individual extracted entries at 512 MiB. `common.bpc` is detected and decoded with the original 20-byte absolute-offset XOR stream key. Mesh and texture BPC files remain ordinary ZIP files.

Path lookup is ASCII case-insensitive and treats slash and backslash equally. Absolute, drive-qualified, control-character and dot-component entry paths are rejected before the catalogue is exposed. Texture thumbnail catalogues are sorted with the same stable ordering as the original client.

## Manifest and resource layer

`AssetManager` reads `data/config.dat` and `data/texdb.dat` from `common.bpc` and mounts only the `CDIMAGE` and `TEXDB` archives named by those manifests. It maintains separate indexes for common files, models, collision streams, animations and TextureDB entries.

Validated common files are extracted to Ariane's private data cache. Existing Ariane text loaders therefore continue to use `FILE*` without knowing about archive I/O, while all archive path validation remains centralized.

## Mesh layer

`.mod` files use the original 28-byte header and eight-round TEA block transform. The RenderWare stream is validated and normalized using the reVC branch's BR material/chunk rules before librw receives it. This preserves frame hierarchy, geometry, morph targets, vertex colours, UV sets, triangles/BinMesh, materials, atomics, NodeName, skin/HAnim, ExtraVertColour and supported MatFX/PBR metadata.

`.cls` collision entries are bounds-checked and converted to complete COLL/COL3 streams before Ariane's existing collision loader sees them. Invalid geometry, indexes, material references, chunk lengths or collision offsets produce a logged error instead of reaching librw unchecked.

Black Russia's extended IPL form is read as:

```
id, model, interior, x, y, z, qx, qy, qz, qw, sx, sy, sz
```

The scale is retained in the instance matrix and is written back in the same form. The ordinary SA form remains supported.

## Texture layer

A `.btx` is parsed as a little-endian `u32` flag prefix followed by KTX 1.1. Every mip record and four-byte alignment boundary is checked. Supported decoding paths include:

- RGB8 and RGBA8;
- RGB565, RGBA4444 and RGBA5551;
- S3TC DXT1, DXT3 and DXT5;
- ETC2 RGB and ETC2 RGBA/EAC;
- all KTX ASTC block sizes from 4x4 through 12x12, including sRGB variants;
- PVRTC1 2bpp and 4bpp RGB/RGBA families.

The `.tmb` archive defines a TextureDB catalogue when present; full `.btx` data is resolved by normalized name from the matching full archive. Ariane decodes to RGBA for backend-independent librw raster creation, uploads every supplied mip level, and completes a partial chain down to 1x1 with bounded box filtering, so assets are not tied to a particular desktop GPU compression extension.

## Validation

`tools/euryopa/tests/brassets_tests.cpp` builds synthetic stored/deflated ZIP data, applies the real `common.bpc` XOR stream in odd-sized chunks, verifies case-insensitive extraction, CRC enforcement and traversal rejection, checks manifest sanitization, parses raw and DXT1 BTX/KTX data, and exercises malformed MOD bounds handling.

A standalone test build can be run with:

```sh
g++ -std=c++14 -O2 -I. -Itools/euryopa/brassets \
  tools/euryopa/tests/brassets_tests.cpp \
  tools/euryopa/brassets/BpcArchive.cpp \
  tools/euryopa/brassets/third_party/astc_decomp.cpp \
  tools/euryopa/brassets/third_party/PVRTDecompress.cpp \
  -o /tmp/brassets_tests && /tmp/brassets_tests
```
