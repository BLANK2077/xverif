"""Multi-version VCS/Verdi toolchain config, detection, resolution, and env building."""

from xverif_loop.toolchains.config import (
    CONFIG_ENV,
    DIST_DIR_ENV,
    SCHEMA_VERSION,
    ToolchainBuildSpec,
    ToolchainConfigError,
    ToolchainEntry,
    ToolchainsConfig,
    load_toolchains_config,
    toolchains_config_fingerprint,
)
from xverif_loop.toolchains.detector import (
    DetectedVersionInfo,
    detect_daidir_version,
    detect_fsdb_version,
    detect_vdb_version,
    normalize_version,
)
from xverif_loop.toolchains.env_builder import (
    build_toolchain_env,
    prepare_lsf_session_env,
)
from xverif_loop.toolchains.resolver import (
    ResolvedToolchain,
    ToolchainResolutionError,
    resolve_toolchain_for_one_shot,
    resolve_toolchain_for_session,
)

__all__ = [
    "CONFIG_ENV",
    "DIST_DIR_ENV",
    "SCHEMA_VERSION",
    "DetectedVersionInfo",
    "ResolvedToolchain",
    "ToolchainBuildSpec",
    "ToolchainConfigError",
    "ToolchainEntry",
    "ToolchainResolutionError",
    "ToolchainsConfig",
    "build_toolchain_env",
    "detect_daidir_version",
    "detect_fsdb_version",
    "detect_vdb_version",
    "load_toolchains_config",
    "normalize_version",
    "prepare_lsf_session_env",
    "resolve_toolchain_for_one_shot",
    "resolve_toolchain_for_session",
    "toolchains_config_fingerprint",
]
