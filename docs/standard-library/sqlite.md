---
title: sqlite
nav_order: 18
---

# `sqlite` module

SQLite databases, with the engine included in Rhodesia: there is nothing else to
install. The module is loaded only by the scripts that ask for it.

```rhodesia
include sqlite

using sqlite.open("app.db") as db {
    sqlite.exec(db, "CREATE TABLE IF NOT EXISTS users (name TEXT, age INTEGER)")
    sqlite.exec(db, "INSERT INTO users VALUES (?, ?)", ("Ana", 31))
    for row in sqlite.query(db, "SELECT * FROM users WHERE age > ?", [18]) {
        println(row["name"], " ", row["age"])
    }
}
```

| Function | Description |
|---|---|
| `sqlite.open(path)` | Open or create a database and return its handle. `":memory:"` keeps it in memory |
| `sqlite.exec(db, sql [, params])` | Run a statement; returns the number of rows inserted, updated or deleted |
| `sqlite.query(db, sql [, params])` | `arr` with one `map` per row, keyed by column name |
| `sqlite.one(db, sql [, params])` | The first row as a `map`, empty if there is none |
| `sqlite.value(db, sql [, params])` | The first column of the first row; an error if there is none |
| `sqlite.insert(db, table, values)` | Insert one row from a record or a `map`; returns its rowid |
| `sqlite.exec_many(db, sql, rows)` | Run a statement once per set of parameters; returns the rows changed |
| `sqlite.transaction(db, fn)` | Call `fn()` in a transaction and return its result |
| `sqlite.last_id(db)` | Rowid of the last inserted row |
| `sqlite.close(db)` | Close the database. A [`using`](../language/using-blocks.md) block does it for you |

## Parameters

Never build SQL by joining strings. Write `?` where a value goes and pass the
values as `params`, in order:

| You have | Write |
|---|---|
| Mixed types | `("Ana", 31)` |
| One string | `("Ana",)` with the trailing comma |
| Numbers only | `[18, 30]` |
| A list built at run time | an `arr` filled with `array.push` |

`[...]` creates a numeric `vec`, so it cannot hold strings. A whole number inside
a `vec` is stored as an integer.

The number of values must match the number of `?`.

## Types

| Rhodesia | SQLite |
|---|---|
| `null` | `NULL` |
| integers, `bool` | `INTEGER` |
| `float64` | `REAL` |
| `str` | `TEXT` |

A `BLOB` column is read as `str`. `NaN` cannot be stored.

## Rules

- One statement per call.
- Two columns with the same name in a result are an error: rename one with `AS`.
- In SQL, `'text'` is a string and `"name"` is an identifier.
- Extensions cannot be loaded.

## Single rows and values

```rhodesia
include sqlite

using sqlite.open("app.db") as db {
    sqlite.exec(db, "CREATE TABLE IF NOT EXISTS users (id INTEGER PRIMARY KEY, name TEXT, age INTEGER)")

    int: id = sqlite.insert(db, "users", {name: "Ana", age: 31})

    map: user = sqlite.one(db, "SELECT * FROM users WHERE id = ?", [id])
    println(user["name"], sqlite.value(db, "SELECT count(*) FROM users"))
}
```

When nothing matches, `one` returns an empty `map` (test it with
`mapping.size`) and `value` raises an error. The keys of `insert` are column names; both they and the table
name are quoted, so they are never read as SQL.

## Bulk inserts

`exec_many` takes an `arr` or a tuple with one parameter set per row. It compiles
the statement once and writes all the rows or none, which on a database file is
far faster than calling `exec` in a loop.

```rhodesia
include sqlite

using sqlite.open("app.db") as db {
    sqlite.exec(db, "CREATE TABLE IF NOT EXISTS users (name TEXT, age INTEGER)")
    sqlite.exec_many(db, "INSERT INTO users VALUES (?, ?)", (("Ana", 31), ("Beto", 17)))
}
```

## Errors and transactions

Errors raised by SQLite can be caught with `try`/`catch`.

`transaction(db, fn)` keeps what `fn` writes only if it returns. If it throws,
everything is undone and the error goes on to the caller. Transactions can be
nested: a failed inner one leaves the outer one usable.

```rhodesia
include sqlite

using sqlite.open("app.db") as db {
    sqlite.transaction(db, lambda() {
        sqlite.exec(db, "UPDATE accounts SET balance = balance - 10 WHERE id = ?", [1])
        sqlite.exec(db, "UPDATE accounts SET balance = balance + 10 WHERE id = ?", [2])
    })
}
```

A function cannot assign to variables outside itself: return what you need from
it. Do not call `COMMIT` or `ROLLBACK` inside it.

`BEGIN`, `COMMIT` and `ROLLBACK` also work through `exec`. Closing a database
with a transaction still open rolls it back.

## Threads

While a query runs, other [threads](thread.md) wait. If a thread writes while
another connection holds a transaction, it waits up to 5 seconds and then fails
with `database is locked`; sharing one connection between threads avoids it.
A shared connection has a single transaction, though: what another thread writes
while `fn` waits for the network or sleeps becomes part of it.

## Deployment

The engine is a separate file, `rhodesia_sqlite.dll` on Windows and
`librhodesia_sqlite.so` on Linux, that must sit next to the `rhodesia`
executable.

## Examples

See [examples/14_sqlite](https://github.com/giulicrenna/rhodesia-lang/tree/main/examples/14_sqlite).
