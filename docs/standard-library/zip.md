---
title: zip
nav_order: 20
---

# `zip` module

`.zip` archives and `.gz` files. It is built in: no `include` needed.

```rhodesia
arr: inputs = array.create(0)
array.push(inputs, "reports")
array.push(inputs, "README.md")
zip.create("backup.zip", inputs)

println(zip.list("backup.zip"))
zip.extract("backup.zip", "restored")
```

| Function | Description |
|---|---|
| `zip.create(archive, inputs)` | Pack a path, or an `arr` of paths; returns the number of entries |
| `zip.list(archive)` | Names of the entries |
| `zip.extract(archive, directory [, overwrite])` | Unpack; returns the paths of the files written |
| `zip.gzip(source, destination)` | Compress one file |
| `zip.gunzip(source, destination)` | Decompress one file |

- A directory is packed with everything under it, under its own name. Links to
  directories are left out.
- `create`, `gzip` and `gunzip` replace their output, like `io.write_file`.
- `extract` fails if a file exists, unless `overwrite: true`.
- Entries that would land outside `directory` (`../`, absolute paths, links) are
  refused before anything is written.
- A damaged entry stops the extraction; files extracted before it stay.
- Zip64 (over 4 GiB or 65534 entries) and encrypted archives are not supported.
