# Development

For contributors and for those who package or deploy meshtinker: the project's goals and conventions, installing and building in detail, how the commands are built, how their outputs are checked, the measurements behind design choices, and the logo.

## Architecture

Each command is its own executable, `meshtinker-<command>`, run through the `meshtinker` wrapper in the style of git: `meshtinker simplify ...` runs `meshtinker-simplify` from the wrapper's directory, or from `PATH`. Several algorithms for one task can then live side by side as commands of their own, such as an experimental variant built from another checkout and put on `PATH`. The commands share their code through one static library, and the binaries link nothing dynamically but the system C library. Linux comes first, then WSL and macOS; Windows isn't built for.

The [contributor guide](../AGENTS.md#architecture) has the details: how the wrapper finds commands, the code layout and the build.
