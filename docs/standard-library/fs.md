---
title: fs
nav_order: 19
---

# `fs` module

Directories, paths, file metadata, atomic writes and locks. It is built in: no
`include` needed. File contents are read and written with [`io`](io.md).

```rhodesia
fs.mkdir("out/reports")
for name in fs.glob("data/**/*.csv") {
    fs.copy(name, fs.join("out/reports", fs.basename(name)), overwrite: true)
}
```

Paths are UTF-8 and `/` works on every platform, Windows included. Returned
paths always use `/`. Failures raise errors that `try`/`catch` can handle.

## Directories and files

| Function | Description |
|---|---|
| `fs.mkdir(path)` | Create a directory and its parents; `false` if it was already there |
| `fs.listdir([path])` | Names in a directory, sorted. Defaults to `"."` |
| `fs.walk([path])` | Every file under a directory, sorted. Directories are not listed |
| `fs.glob(pattern)` | Paths matching a pattern |
| `fs.rmdir(path [, recursive])` | Remove a directory; `false` if it does not exist. It must be empty unless `recursive` |
| `fs.rename(source, destination [, overwrite])` | Move or rename |
| `fs.copy(source, destination [, overwrite])` | Copy a file or a whole directory |

`rename` and `copy` fail if the destination exists, unless `overwrite: true`.
Copying a directory over an existing one merges them.

In a `glob` pattern, `*` matches any part of a name, `?` one character and `**`
any number of directories. Matching with wildcards is case-sensitive, and names
that start with `.` only match a pattern that starts with `.`.

`rmdir`, `walk` and `glob` with `**` never follow symbolic links or Windows
junctions: removing a tree removes the link and leaves its target alone.
`copy` stops with an error on a link to a directory.

## Paths

| Function | Example | Result |
|---|---|---|
| `fs.join(part, ...)` | `fs.join("a", "b", "c.txt")` | `a/b/c.txt` |
| `fs.basename(path)` | `fs.basename("a/b/c.txt")` | `c.txt` |
| `fs.dirname(path)` | `fs.dirname("a/b/c.txt")` | `a/b` |
| `fs.ext(path)` | `fs.ext("a/b/c.txt")` | `.txt` |
| `fs.abs(path)` | `fs.abs("x/../y")` | current directory + `/y` |

## Metadata

| Function | Description |
|---|---|
| `fs.exists(path)` | True for files, directories and links |
| `fs.is_file(path)`, `fs.is_dir(path)` | Follow links |
| `fs.is_symlink(path)` | True for symbolic links and Windows junctions |
| `fs.stat(path)` | Record, see below |
| `fs.chmod(path, mode)` | Set permissions from an octal string such as `"644"` |
| `fs.symlink(target, link)` | Create a symbolic link |

`fs.stat` returns `type` (`"file"`, `"dir"`, `"symlink"` for a broken link, or
`"other"`), `size` in bytes, `modified` in seconds since the Unix epoch (see
[`datetime.from_timestamp`](datetime.md)), `permissions` and `is_symlink`.

```rhodesia
record: info = fs.stat("data.csv")
println(info.type, " ", info.size, " ", info.permissions)
```

On Windows, permissions only tell read-only apart from writable, and creating
links needs developer mode or an elevated process.

## Atomic writes

`fs.write_atomic(path, data)` writes to a temporary file and then replaces
`path`, so another process reads either the old content or the new one. `data`
is a `str`, or an `arr` or `vec` of bytes.

## Locks

| Function | Description |
|---|---|
| `fs.lock(path [, timeout])` | Lock a file, creating it if needed; returns a handle |
| `fs.unlock(handle)` | Release it; `using` does it for you |

The lock is exclusive between processes and between tasks of one script.
Without `timeout` it waits as long as needed; with it, in seconds, it raises an
error when the time is up. `timeout: 0` tries once. Locking a file that the same
task already holds, without a timeout, waits forever.

```rhodesia
using fs.lock("app.lock", timeout: 5) as held {
    fs.write_atomic("state.json", json.stringify({runs: 1}))
}
```

Lock a file of its own, such as `app.lock`: it is not deleted afterwards, and
programs that do not use `fs.lock` are not stopped from touching your data.
