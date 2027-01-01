# lscode

A lightweight language server (LSP) for Linux. It answers from an index on disk instead of
keeping a live model of the whole project in memory.

Language servers such as rust-analyzer and clangd load the project with all its dependencies,
take gigabytes of memory and do it again after every restart. With lscode an indexer does that
work once and exits. lscode keeps the result in a database inside the project and only looks
things up there, so it starts at once and takes megabytes, not gigabytes.

**lscode does only what it is asked.** It never starts indexing by itself, does not watch your
files and does not guess: when something is unclear, it returns an error that says what is
wrong. When to index is up to the editor.

What it gives:

- **Navigation:** go to definition and implementation, references, hover, search for a symbol
  by name.
- **Completion:** at most five suggestions, which stay out of the way while you type.
- **Documentation as code:** a mention such as `DR-58` or `SPEC 7.2` in a comment leads to that
  section of the project documents, and back.
- **Changes since the last indexing:** the editor asks how many lines have changed on disk and
  decides whether the index is worth updating.

Languages: C, C++ and Rust; Markdown for documentation.

## Install

Download the Debian packages (amd64, built on Debian 13) from the
[releases](https://github.com/zmc-project/lscode/releases):

```sh
sudo apt install ./lscode_*.deb
```

Each language needs its indexer:

- **C and C++** — `sudo apt install ./lscode-scip-clang_*.deb`. It downloads
  [scip-clang](https://github.com/sourcegraph/scip-clang) (about 150 MB) from GitHub and checks
  its sha256.
- **Rust** — `rustup component add rust-analyzer`, or `sudo apt install rust-analyzer` if you do
  not use rustup.

## Describe the project

lscode indexes what is named in `.lscode.json` in the project root, and nothing else:

```json
{
  "version": 1,
  "rust": { "cargo": "Cargo.toml" },
  "cxx":  { "compdb": "build/compile_commands.json" },
  "docs": { "files": ["doc/**/*.md", "README.md"] }
}
```

Keep only the keys your project needs. You can also give an AI agent the prompt
`/usr/share/lscode/prompt.md`, and it will write the file. The index lives in `.lscode/`, which
git ignores.

## Connect an editor

lscode is made for [ZMC](https://github.com/zmc-project/zmc), and any other LSP client can
connect to it. It is not a drop-in server, though: the client starts indexing with the
`lscode.reindex` command, works in UTF-8 positions, and sends the typed line before it asks for
completion. Everything a client has to do is in [doc/integration.md](doc/integration.md), in
Ukrainian.

## What to expect

- The code of libraries (the standard library, crates, system headers) is not indexed: you
  cannot go to it, and completion does not know its members.
- Code written after the last indexing is not in the index until the client asks to update it.
- Indexing Rust is expensive: on a large workspace it takes minutes and gigabytes of memory,
  even for one changed line. Between indexings lscode needs neither.
- lscode shows no compiler errors, does not format and does not rename.
- This repository is a read-only mirror of releases, and pull requests are not accepted.

## Build from source

You need a C++20 compiler and these packages (Debian / Ubuntu names):

```sh
sudo apt install build-essential debhelper meson ninja-build pkgconf \
  liblmdb-dev libjsoncpp-dev libxxhash-dev git
```

Build the Debian packages:

```sh
git clone https://github.com/zmc-project/lscode && cd lscode
dpkg-buildpackage -us -uc -b      # the packages appear in the parent directory
```

Or build and install without them:

```sh
meson setup build && meson compile -C build && meson test -C build
sudo meson install -C build
```

In that case put the `scip-clang` binary into `/usr/local/lib/lscode/` yourself. lscode also
needs `git` at run time to count changes.

Comments in the code are in Ukrainian. `SPEC`, `PRD` and `DR-…` in them refer to internal design
documents, which are not published.

## License

[MIT](LICENSE)
