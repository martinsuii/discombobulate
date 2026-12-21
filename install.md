# Install (instructions for AI agents)

Install the newest released `discombobulate` executable into a local bin directory that is on `PATH`.

1. **Choose and verify the local bin directory.** Use `${XDG_BIN_HOME:-$HOME/.local/bin}` and make sure it exists and is on `PATH`:

   ```sh
   BIN="${XDG_BIN_HOME:-$HOME/.local/bin}"
   mkdir -p "$BIN"
   case ":$PATH:" in
     *":$BIN:"*) ;;
     *) export PATH="$BIN:$PATH" ;;
   esac
   case ":$PATH:" in
     *":$BIN:"*) ;;
     *) echo "error: $BIN is not on PATH; add it to your shell profile" >&2; exit 1 ;;
   esac
   ```

   If `$BIN` was not already on `PATH`, also add it persistently to the user's shell profile (for example `export PATH="$HOME/.local/bin:$PATH"` in `~/.bashrc`, `~/.zshrc`, or `~/.profile`).

2. **Find the newest release executable.** Prefer the GitHub CLI:

   ```sh
   gh release view --repo martinsuii/discombobulate --json tagName,assets \
     --jq '.tagName, (.assets[] | select(.name == "discombobulate-linux-x86_64") | .name)'
   ```

   If `gh` is unavailable, use the latest-release download URL directly:

   ```sh
   curl -fL https://github.com/martinsuii/discombobulate/releases/latest/download/discombobulate-linux-x86_64 -o "$BIN/discombobulate"
   ```

   Or with `gh`:

   ```sh
   gh release download --repo martinsuii/discombobulate --pattern discombobulate-linux-x86_64 --dir "$BIN" --clobber
   ```

   The published executable is for Linux x86_64. On another platform, build from source with `make` (see `README.md`) instead of downloading the wrong binary.

3. **Install it into the local bin directory.** Make it executable and verify it resolves on `PATH`:

   ```sh
   chmod +x "$BIN/discombobulate"
   command -v discombobulate
   ```

   `command -v discombobulate` must print `$BIN/discombobulate`. If it prints something else, fix `PATH` or remove the conflicting executable before proceeding.

4. **Smoke-test only.** Confirm the binary runs without touching any user files:

   ```sh
   discombobulate --help >/dev/null
   ```

   Do not run the tool against real files or disks as part of installation. It deliberately destroys data.
