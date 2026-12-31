# Install the xverif plugin

The plugin contains the five top-level skills, the MCP server, CLI wrappers and
build sources. Use a clean distribution of this repository. The portable
[Agent Plugins 1.0.0](https://agent-plugins.org/specification) files serve Codex and
Antigravity CLI. Claude Code has a separate manifest. OpenCode uses its native
skill paths and MCP configuration. No global skill copy is required.

## Select a runtime

**Self-contained (default).** Put Python 3.11+ on the host's PATH. Leave
`XVERIF_HOME` and `XVERIF_PYTHON` unset. Run the following commands from the
installed plugin root or an identical clean checkout with the same Python minor
version and user cache. The host may need a restart after setup.

```bash
python3 scripts/xverif_plugin.py init
python3 scripts/xverif_plugin.py doctor
```

`init` uses venv and pip to install the dependencies declared by xverif-mcp
and xwaveform under `$XDG_CACHE_HOME/xverif-plugin` (default
`~/.cache/xverif-plugin`). Use your approved package index or pip wheelhouse.
A preconfigured Python with those packages can run without init. The launcher
prefers an explicit absolute `XVERIF_PYTHON`, then the managed environment,
then the invoking Python. A missing dependency is an error. Server startup never
downloads packages, compiles code or captures shell variables to disk.

**Shared Runtime.** Export these settings in the environment that launches the
host. Point to the complete, compatible installation and its Python interpreter.
The launcher uses that tree for Python modules, schemas and executables. It
does not install into the shared tree or silently select bundled tools on error.

```bash
export XVERIF_HOME=/absolute/path/to/shared/xverif
export XVERIF_PYTHON=/absolute/path/to/prepared/bin/python
python3 scripts/xverif_plugin.py doctor
```

Shared mode uses the invoking interpreter when `XVERIF_PYTHON` is omitted.
Unset both variables to return to managed mode. A host that restricts inherited
variables needs these settings in its own local environment configuration.
Keep site paths, credentials and license settings out of distributed manifests.

## Connect one host

Use one registration per host. Disable any previous manually registered xverif
server and duplicate skill copies before enabling the plugin. The existing
`make install-all-skill` workflow remains available separately.

### Codex

```bash
codex plugin marketplace add BLANK2077/xverif
codex plugin add xverif@xverif
codex plugin list --marketplace xverif
codex mcp list
```

For local testing, supply the absolute path of a clean checkout instead of
`BLANK2077/xverif`. The marketplace points at the whole repository, so do
not install from a working copy containing private files, logs or local builds.

### Claude Code

Use the Claude Code commands in a trusted session.

```text
/plugin marketplace add BLANK2077/xverif
/plugin install xverif@xverif
```

The [Claude manifest](../.claude-plugin/plugin.json) and [.claude-plugin/mcp.json](../.claude-plugin/mcp.json)
use the same skill directories and launcher as the portable package.

### Antigravity CLI

```bash
agy plugin install https://github.com/BLANK2077/xverif
```

For a local checkout, run `agy plugin validate .` followed by
`agy plugin install "$PWD"`. The native `mcp_config.json` points to the same launcher for
CLI installations with portable Agent Plugins support turned off. The root
`AGENTS.md` contains contributor instructions and intentionally stays outside
the installed plugin rules.

### OpenCode v2

Use a stable checkout. This adapter emits an [OpenCode configuration](https://opencode.ai/docs/config)
with absolute paths. It never overwrites the user's existing configuration.

```bash
mkdir -p "${XDG_CONFIG_HOME:-$HOME/.config}/xverif"
export OPENCODE_CONFIG="${XDG_CONFIG_HOME:-$HOME/.config}/xverif/opencode.json"
python3 scripts/xverif_plugin.py opencode > "$OPENCODE_CONFIG"
opencode
```

If you already set `OPENCODE_CONFIG`, merge the printed `skills` list and
`mcp.servers.xverif` entry into that configuration instead. Recreate the
entry after moving the checkout or Python. Check `/mcps` after the agent
loads. No JavaScript extension is needed.

## Native tools on Linux

A working stdio connection supports a license-free smoke test. Ask the host to
call `xverif_bit_convert` on `8'hA5` and verify decimal 165. The portable
server uses the standard xverif MCP backend settings. Set the appropriate
`XVERIF_MCP_BACKEND` and scheduler environment before starting the host.
For example, set `XVERIF_MCP_BACKEND=lsf` and your approved
`XVERIF_LSF_SESSION_QUEUE` where licensed work requires LSF. The underlying
server defaults to direct execution. See [MCP setup](../xverif_mcp/README.md).

When using [multiple VCS/Verdi versions](../xverif_mcp/README.md#多版本-vcsverdi-工具链路由),
set `XVERIF_TOOLCHAINS_CONFIG` to the approved configuration. Use the existing
`tools/build_toolchains.py` workflow with an external distribution directory.
The plugin passes the configuration to the selected MCP runtime. In this mode
`doctor --native` runs the runtime's toolchain doctor without ABI or database probes.

For a single self-contained native build, first prepare the [build environment](../README.md#requirements)
and check [external dependencies](../THIRD_PARTY.md). Run the explicit build
on an authorized Linux build host or via the site's scheduler.

```bash
python3 scripts/xverif_plugin.py build
python3 scripts/xverif_plugin.py doctor --native
```

The build runs the repository's xdebug and xcov Makefile targets in a private
staging directory. Only completed builds become available. Use the same cache
and toolchain environment at build and launch time. Cluster workers need
access to the selected installation and cache. Re-run build after source or
EDA environment changes. Use a fresh cache after replacing a compiler or
vendor installation in place. Shared mode expects the administrator to build
the tools independently.

`doctor` verifies the server import and lists missing native executables.
`doctor --native` also requires all three executables. Neither command opens
a design, validates a license or proves that a particular FSDB can be read.
No Synopsys tools, headers, databases or licensed binaries ship with the plugin.
