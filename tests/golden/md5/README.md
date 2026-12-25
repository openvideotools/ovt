# Decoded-picture MD5 references

Per-frame MD5 lists for the decoded-picture MD5 suite (chapter 14 §14.5.2/§14.5.3, WI-1.574,
`core/tests/decode/test_decode_md5_corpus.cpp`). One file `<corpus id>.md5` per manifest entry whose `tests` list
`md5` and whose package hash is not fetched with the stream (manifest `extract.md5_member`).

`aom_*.md5` are AOM's own reference lists, copied byte for byte from the test data bucket: for the manifest entry with
`url` `https://storage.googleapis.com/aom-test-data/<vector>`, the file is `<url>.md5`. Each line is
`<md5>  <vector>-<w>x<h>-<frame>.i420`, one per output frame (libaom `test/test_vector_test.cc`): the MD5 of the
cropped Y, U, V planes, 16-bit little-endian samples above 8 bits, film grain applied. To refresh them:

```sh
python3 - <<'EOF'
import json, urllib.request
for e in json.load(open("tests/corpora/manifest.json"))["entries"]:
    if e["source"] == "aom" and "md5" in e["tests"]:
        urllib.request.urlretrieve(e["url"] + ".md5", f"tests/golden/md5/{e['id']}.md5")
EOF
```

Licence: as the AOM test vectors (BSD-2-Clause, `REUSE.toml`).
