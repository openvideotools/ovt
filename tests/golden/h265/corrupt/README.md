# H.265 picture-hash corrupt set (WI-4.596)

Nine 128x96 4:2:0 8-bit low-delay P streams of 24 pictures (one IDR, no B pictures, one slice per picture, one
suffix SEI `decoded_picture_hash` per picture). Each hash type has a clean stream and two corrupted ones.
`core/tests/verify/test_verify_picture_hash.cpp` decodes them with an analysis plugin and checks the hash SEI of
every picture against the plugin's reconstruction (chapter 14 §14.5.4).

| File                                                  | `hash_type` | Corruption                                     | Pictures that must mismatch |
| ----------------------------------------------------- | ----------- | ---------------------------------------------- | --------------------------- |
| `md5_clean.bit`, `crc_clean.bit`, `checksum_clean.bit` | 0, 1, 2     | none                                           | none                        |
| `<kind>_sei_f17.bit`                                  | 0, 1, 2     | lowest bit of the first hash byte of picture 17 | 17 only                     |
| `<kind>_slice_f17.bit`                                | 0, 1, 2     | slice byte 20 of picture 17 inverted           | 17 and every later picture  |

Picture numbers are decode indices from 0. The slice corruption propagates because every picture references its
predecessor.

## Regeneration

```sh
for h in 1:md5 2:crc 3:checksum; do
  kind=${h#*:}; id=${h%:*}
  ffmpeg -f lavfi -i testsrc2=size=128x96:rate=30:duration=1 -frames:v 24 -c:v libx265 -pix_fmt yuv420p \
    -x265-params "hash=$id:keyint=1000:min-keyint=1000:bframes=0:threads=1:frame-threads=1:pools=none:log-level=none:repeat-headers=1:rc-lookahead=0:no-open-gop=1" \
    -f hevc ${kind}_clean.bit
  if [ "$kind" = crc ]; then  # x265's chroma CRCs are wrong (below): write the D.3.19 values
    mv crc_clean.bit crc_x265.bit && python3 tools/h265_set_crc_sei.py --size 128x96 crc_x265.bit crc_clean.bit
  fi
  python3 tools/corrupt.py --codec h265 --flip-hash-sei --frame 17 ${kind}_clean.bit ${kind}_sei_f17.bit
  python3 tools/corrupt.py --codec h265 --flip-slice-data --frame 17 --byte 20 ${kind}_clean.bit ${kind}_slice_f17.bit
done
```

The streams were made with FFmpeg 6.1 and x265 3.5; x265 has no determinism promise across versions, so the files
are committed and the test never regenerates them. FFmpeg only verifies MD5 hashes (`-err_detect crccheck`), and
reports the pictures above for the MD5 pair; CRC and checksum are checked by the test alone.

x265 3.5 `hash=2` writes luma CRCs that follow H.265 D.3.19 but chroma CRCs that do not match the decoded chroma
planes (the MD5 and checksum it writes do). `crc_clean.bit` therefore has its CRC values rewritten by
`tools/h265_set_crc_sei.py`, which computes them bitwise from an FFmpeg decode, independently of
`core/src/decode/picture_hash.cpp`.

SHA-256 of the committed files:

```text
293c6bd08f3bf6b3b927cd75bc0c56d1ab5ddbee0ad1686224e218d627debbda  md5_clean.bit
34c0382c188f0d927d6ce7730fb0e01f31f706f7d256e6bc2844488912637c90  md5_sei_f17.bit
b55102da599f6859b7b887e3f363240c6b2d66f7ec00398dcf94fa8ce90a00a9  md5_slice_f17.bit
74ef7715295e315ce943ef51ba9348b76d336095c06258e735e44073006ed890  crc_clean.bit
769bb1eabd361fa42af309076a0eb4ef4ec0be82c53eb73384870cc851af6a53  crc_sei_f17.bit
8c9d0e90c1e9c7eee24c8e091e032e5e7e9cb5f3f9d7cb7c4b72f4bf026f0e7b  crc_slice_f17.bit
fd05326c6b0e94872a72c50573a8fb2bf32c2962ea9dac4ab9e1068e70fe9781  checksum_clean.bit
04c10eab69f441549fe9724d7defb107fd44f08e5dcde88fd613811a1489170d  checksum_sei_f17.bit
f9fb2c20f8c873303598b46b7505fb97748e93f7d6051d33aa73e7cf1c2a0574  checksum_slice_f17.bit
```
