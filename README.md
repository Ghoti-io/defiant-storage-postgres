# Ghoti.io Defiant Storage Postgres

Keeps [Defiant Storage](https://github.com/Ghoti-io/defiant-storage) data in
PostgreSQL. All the sites share one database, and each gets a schema (a separate
set of tables) of its own.

It is written in C17, works from C++, and is part of the
[Ghoti.io suite](https://github.com/Ghoti-io/suite).

> **Early development.** Do not use Defiant for anything real yet. Its API and
> the way it stores data can still change.

## A first look

This program, `visits.c`, counts how often it has been run. It needs a PostgreSQL
server, and a user who may create schemas in the database:

```c
#include <ghoti.io/defiant-storage-postgres/defiant-storage-postgres.h>
#include <ghoti.io/defiant-storage/defiant-storage.h>
#include <stdio.h>

int main(void) {
  GDEFSPG_Options options;
  gdefspg_options_default(&options);
  options.conninfo = "host=localhost dbname=site user=defiant";

  // This does not connect yet. The first read or write does.
  GDEFSTOR_Store * store = NULL;
  if (gdefspg_model_store_create(&options, NULL, NULL, &store) != GDEFSPG_OK) {
    fprintf(stderr, "could not open the store\n");
    return 1;
  }

  // Take the next number and store it, in one write.
  GDEFSTOR_Write * write = NULL;
  uint64_t visits = 0;
  int ok = 0;
  if (gdefstor_write_begin(store, "site-a", 6, NULL, &write) == GDEFSTOR_OK) {
    if (gdefstor_counter_next(write, "visits", 6, &visits) == GDEFSTOR_OK) {
      ok = gdefstor_write_commit(write) == GDEFSTOR_OK;
    }
    else {
      gdefstor_write_abort(write);
    }
  }
  if (ok) {
    printf("visit number %d\n", (int)visits);
  }
  else {
    fprintf(stderr, "could not count the visit\n");
  }

  gdefstor_store_destroy(store);
  return ok ? 0 : 1;
}
```

The first run prints `visit number 1`, and the next one `visit number 2`.

## How the Defiant libraries fit together

Defiant is a self-hosted framework: software for building websites and
applications that you run on your own server. It looks after accounts,
permissions, content with its full history, page templates and add-on modules.
One installation can hold several separate sites, and keeps their data apart. The
web is its first front end.

It is split into libraries, each building on the ones below it:

| If you want to... | Start with |
| --- | --- |
| Run a Defiant site, or see what it does | [Defiant Web](https://github.com/Ghoti-io/defiant-web) |
| Work with accounts, permissions, content and templates from C | [Defiant Core](https://github.com/Ghoti-io/defiant-core) |
| Store content with its history, without the rest of the framework | [Defiant Storage](https://github.com/Ghoti-io/defiant-storage), plus one of the next three |
| ...in memory, for tests | [Defiant Storage Memory](https://github.com/Ghoti-io/defiant-storage-memory) |
| ...in SQLite files | [Defiant Storage SQLite](https://github.com/Ghoti-io/defiant-storage-sqlite) |
| ...in PostgreSQL | [Defiant Storage Postgres](https://github.com/Ghoti-io/defiant-storage-postgres) |
| Add support for another SQL database | [Defiant Storage SQL](https://github.com/Ghoti-io/defiant-storage-sql) |
| Check that a page does not reveal internal ids | [Defiant Test](https://github.com/Ghoti-io/defiant-test) |

[Vendor SQLite](https://github.com/Ghoti-io/vendor-sqlite) is SQLite itself, packaged to build with the
rest. If you are new here, start with Defiant Web.

## Get it

Defiant Storage Postgres comes with the Ghoti.io suite. Follow the
[suite's instructions](https://github.com/Ghoti-io/suite) to build and install
the libraries, then compile your program with:

```bash
cc -o visits visits.c $(pkg-config --cflags --libs ghoti.io-defiant-storage-postgres-0)
```

The suite's "Use a library in your program" section covers the setup this
command needs.

You also need `libpq`, the PostgreSQL client library, with its development files.
It has to be version 17 or newer.

## What's in the box

It is all in [`model.h`](include/ghoti.io/defiant-storage-postgres/model.h):

| I want to... | Function |
| --- | --- |
| Open a store for content | `gdefspg_model_store_create()` |
| Open a store for encryption keys | `gdefspg_keystore_create()` |
| Set the connection, timeouts and caches | `gdefspg_options_default()`, then edit the fields |
| Find out which schema a site is in | `gdefspg_schema_name()` |

Everything after that is
[Defiant Storage](https://github.com/Ghoti-io/defiant-storage): use its functions to
read and write.

## Good to know

- **Opening a store does not connect.** A wrong password shows up on the first read
  or write.
- **`GDEFSTOR_ERR_BUSY` means try again.** You get it when two writers collide or
  a lock takes too long. The wait for a lock is 5 seconds unless you change
  `lock_timeout_ms`, and it cannot be 0.
- **Long site names are refused.** A schema name can be 63 bytes, and it holds the
  site's name in hexadecimal.
- **Schemas it doesn't recognize are left alone.** It refuses them and prints why,
  or tells your `on_refusal` function.
- **Give the key store a database of its own.** After you erase a key, PostgreSQL's
  write-ahead log and its archives can still hold it. Expiring those is up to you.
- **Use a store from one thread at a time.**

## Learn more

[The Postgres guide](documentation/postgres.md) covers connections, transactions,
indexes and testing. For the full reference, run `make docs` and open
`docs/html/index.html`.

## Platforms and status

Defiant Storage Postgres has not had its first release, so its API and its tables
can still change. It supports everything in the Defiant Storage interface. The
`defiant` program does not use it yet, so it is for programs of your own.

| Platform | State |
| --- | --- |
| Linux | The main platform, tested against PostgreSQL 18 |
| Windows | Not tested |
| macOS | Not tested |

## Working on Defiant Storage Postgres

It needs [Defiant Storage](https://github.com/Ghoti-io/defiant-storage),
[Defiant Storage SQL](https://github.com/Ghoti-io/defiant-storage-sql) (which writes the SQL)
and `libpq`. The tests also need
[GoogleTest](https://github.com/google/googletest) and the memory and SQLite
storage libraries, to compare answers with.

The tests need a PostgreSQL server. [`tools/pg-test.sh`](tools/pg-test.sh) starts a
temporary one in Podman or Docker, runs a command, and removes it.
[Building and testing](documentation/postgres.md#6-building-and-testing) has the
steps, including the build image. Without a server the tests fail. Set
`GDEFSPG_TEST_SKIP_SERVER=1` to skip them instead.

| Command | What it does |
| --- | --- |
| `make test` | Runs the tests (needs a server, as above) |
| `make check-pg` | Plants mistakes in the code and checks that the tests catch them (needs a server) |
| `make test-asan` | Runs the tests with memory and undefined-behavior checks |
| `make docs` | Builds the reference manual |

## License

LGPL-3.0-only. See [COPYING.LESSER](COPYING.LESSER), and [COPYING](COPYING) for
the GPL text it builds on.

Contributions are not being accepted at this time.
[CONTRIBUTING.md](CONTRIBUTING.md) says what helps instead.
