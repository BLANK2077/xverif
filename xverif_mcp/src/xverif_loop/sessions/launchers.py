"""Launchers for --stdio-loop backend processes (direct, LSF, Slurm)."""
from __future__ import annotations

from pathlib import Path
import shlex
import subprocess
import sys
import time
from dataclasses import dataclass
from typing import Any, Optional

from xverif_loop.lsf.adapter import LSF_CODEC
from xverif_loop.lsf.bsub import BsubOptions, BsubRunner
from xverif_loop.lsf.protocol import JsonlProcess
from xverif_loop.config import RuntimeConfig
from xverif_loop.logging import StructuredLogger, argv_hash
from xverif_loop.sessions.scheduler import (
    ResolvedSubmission,
    SchedulerCodec,
    SchedulerOptions,
)
from xverif_loop.slurm.adapter import SLURM_CODEC, SallocRunner
from xverif_loop.slurm.salloc import slurm_job_gone

Json = dict[str, Any]


@dataclass
class LaunchConfig:
    alias: str
    xdebug_bin: str
    runtime: RuntimeConfig
    logger: StructuredLogger
    backend: str = "xdebug"
    tool_bin: Optional[str] = None
    queue: Optional[str] = None
    resource: Optional[str] = None
    resources: tuple[str, ...] = ()
    bsub_args: Optional[str] = None
    salloc_args: Optional[str] = None
    job_name: Optional[str] = None
    wall_time: Optional[str] = None
    startup_timeout_sec: float = 60.0
    lsf_environment_fingerprint: Optional[str] = None
    env: Optional[dict[str, str]] = None


class LauncherTerminationError(RuntimeError):
    """Termination failed after all applicable cleanup stages were attempted."""

    def __init__(self, message: str, result: Json) -> None:
        self.result = result
        super().__init__(message)


def _terminate_process(handle: JsonlProcess) -> Json:
    started = time.monotonic()
    try:
        result = handle.terminate()
    except LauncherTerminationError:
        raise
    except Exception as exc:
        structured = {
            "ok": False,
            "stage": "process",
            "error_type": type(exc).__name__,
            "elapsed_ms": int((time.monotonic() - started) * 1000),
        }
        raise LauncherTerminationError(
            "loop process termination failed",
            structured,
        ) from exc
    if (
        not isinstance(result, dict)
        or not isinstance(result.get("ok"), bool)
    ):
        raise LauncherTerminationError(
            "loop process termination returned an invalid result",
            {
                "ok": False,
                "stage": "process",
                "error_type": "InvalidTerminationResult",
                "elapsed_ms": int((time.monotonic() - started) * 1000),
            },
        )
    if not result["ok"]:
        raise LauncherTerminationError(
            "loop process termination was not confirmed",
            result,
        )
    return result


def _run_bkill(*, job_id: str | None = None,
               job_name: str | None = None,
               alias: str | None = None,
               runtime: RuntimeConfig,
               logger: StructuredLogger) -> Json:
    if (job_id is None) == (job_name is None):
        raise ValueError("exactly one of job_id or job_name is required")
    command = shlex.split(runtime.lsf_bkill_command)
    if not command:
        raise LauncherTerminationError(
            "XVERIF_LSF_BKILL resolved to an empty command",
            {"ok": False, "stage": "bkill", "error_type": "EmptyCommand"},
        )
    target_type = "job_id" if job_id is not None else "job_name"
    target = job_id if job_id is not None else job_name
    argv = command + ([str(job_id)] if job_id is not None else ["-J", str(job_name)])
    started = time.monotonic()
    try:
        completed = subprocess.run(
            argv,
            timeout=runtime.bkill_timeout_sec,
            check=False,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
        )
    except Exception as exc:
        result = {
            "ok": False,
            "stage": "bkill",
            "target_type": target_type,
            "target": target,
            "error_type": type(exc).__name__,
            "elapsed_ms": int((time.monotonic() - started) * 1000),
        }
        logger.try_lsf(
            alias,
            f"bkill.by_{target_type}",
            False,
            **{key: value for key, value in result.items() if key != "ok"},
        )
        raise LauncherTerminationError("LSF bkill invocation failed", result) from exc
    combined_output = f"{completed.stdout or ''}\n{completed.stderr or ''}".lower()
    already_gone = completed.returncode != 0 and any(
        marker in combined_output
        for marker in (
            "already finished",
            "has already finished",
            "is not found",
            "no matching job",
            "already exited",
        )
    )
    result = {
        "ok": completed.returncode == 0 or already_gone,
        "stage": "bkill",
        "target_type": target_type,
        "target": target,
        "returncode": completed.returncode,
        "stdout_present": bool(completed.stdout),
        "stderr_present": bool(completed.stderr),
        "elapsed_ms": int((time.monotonic() - started) * 1000),
    }
    if already_gone:
        result["status"] = "already_finished"
    logger.try_lsf(
        alias,
        f"bkill.by_{target_type}",
        result["ok"],
        **{key: value for key, value in result.items() if key != "ok"},
    )
    if not result["ok"]:
        raise LauncherTerminationError(
            f"LSF bkill exited with status {completed.returncode}",
            result,
        )
    return result


def _run_scancel(*, job_id: str | None = None,
                 job_name: str | None = None,
                 alias: str | None = None,
                 runtime: RuntimeConfig,
                 logger: StructuredLogger) -> Json:
    if (job_id is None) == (job_name is None):
        raise ValueError("exactly one of job_id or job_name is required")
    command = shlex.split(runtime.slurm_scancel_command)
    if not command:
        raise LauncherTerminationError(
            "XVERIF_SLURM_SCANCEL resolved to an empty command",
            {"ok": False, "stage": "scancel", "error_type": "EmptyCommand"},
        )
    target_type = "job_id" if job_id is not None else "job_name"
    target = job_id if job_id is not None else job_name
    argv = command + (
        [str(job_id)] if job_id is not None else [f"--name={job_name}"]
    )
    started = time.monotonic()
    try:
        completed = subprocess.run(
            argv,
            timeout=runtime.scancel_timeout_sec,
            check=False,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
        )
    except Exception as exc:
        result = {
            "ok": False,
            "stage": "scancel",
            "target_type": target_type,
            "target": target,
            "error_type": type(exc).__name__,
            "elapsed_ms": int((time.monotonic() - started) * 1000),
        }
        logger.try_slurm(
            alias,
            f"scancel.by_{target_type}",
            False,
            **{key: value for key, value in result.items() if key != "ok"},
        )
        raise LauncherTerminationError("Slurm scancel invocation failed", result) from exc
    combined_output = f"{completed.stdout or ''}\n{completed.stderr or ''}".lower()
    already_gone = completed.returncode != 0 and any(
        marker in combined_output
        for marker in (
            "invalid job id",
            "already completed",
            "no jobs",
        )
    )
    result = {
        "ok": completed.returncode == 0 or already_gone,
        "stage": "scancel",
        "target_type": target_type,
        "target": target,
        "returncode": completed.returncode,
        "stdout_present": bool(completed.stdout),
        "stderr_present": bool(completed.stderr),
        "elapsed_ms": int((time.monotonic() - started) * 1000),
    }
    if already_gone:
        result["status"] = "already_finished"
    logger.try_slurm(
        alias,
        f"scancel.by_{target_type}",
        result["ok"],
        **{key: value for key, value in result.items() if key != "ok"},
    )
    if not result["ok"]:
        raise LauncherTerminationError(
            f"Slurm scancel exited with status {completed.returncode}",
            result,
        )
    return result


def _verify_slurm_gone(*, job_id: str,
                       alias: str | None,
                       runtime: RuntimeConfig,
                       logger: StructuredLogger) -> Json:
    command = shlex.split(runtime.slurm_squeue_command)
    argv = command + ["-h", "-j", str(job_id), "-o", "%i"]
    started = time.monotonic()
    try:
        completed = subprocess.run(
            argv,
            timeout=runtime.scancel_timeout_sec,
            check=False,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
        )
    except Exception as exc:
        result = {
            "ok": True,
            "stage": "squeue",
            "status": "verification_unavailable",
            "verified_gone": None,
            "error_type": type(exc).__name__,
            "elapsed_ms": int((time.monotonic() - started) * 1000),
        }
        logger.try_slurm(
            alias, "scancel.verify", True,
            **{key: value for key, value in result.items() if key != "ok"},
        )
        return result
    gone = slurm_job_gone(completed.returncode, completed.stdout, completed.stderr)
    result = {
        "ok": gone is not False,
        "stage": "squeue",
        "status": (
            "confirmed_gone"
            if gone is True
            else "still_present"
            if gone is False
            else "verification_unavailable"
        ),
        "verified_gone": gone,
        "returncode": completed.returncode,
        "stdout_present": bool(completed.stdout),
        "stderr_present": bool(completed.stderr),
        "elapsed_ms": int((time.monotonic() - started) * 1000),
    }
    logger.try_slurm(
        alias, "scancel.verify", result["ok"],
        **{key: value for key, value in result.items() if key != "ok"},
    )
    return result


def _loop_cmd(cfg: LaunchConfig) -> list[str]:
    cmd = [cfg.tool_bin or cfg.xdebug_bin, "--stdio-loop"]
    if cfg.backend == "xdebug":
        cmd.append("--json")
    return cmd


def wrap_environment_command(
    command: list[str],
    *,
    protocol: str | None,
    environment_fingerprint: str | None,
) -> list[str]:
    if environment_fingerprint is None:
        return command
    package_root = str(Path(__file__).resolve().parents[2])
    bootstrap = (
        "import sys; sys.path.insert(0, sys.argv.pop(1)); "
        "from xverif_loop.remote_env import main; raise SystemExit(main())"
    )
    wrapped = [sys.executable, "-c", bootstrap, package_root]
    if protocol:
        wrapped.extend(["--protocol", protocol])
    wrapped.append("--")
    wrapped.extend(command)
    return wrapped


# Backward-compatible alias for the LSF-only name.
wrap_lsf_environment_command = wrap_environment_command


class Launcher:
    mode: str = "unknown"

    @property
    def scheduled(self) -> bool:
        return self.mode in {"lsf", "slurm"}

    def start(self, cfg: LaunchConfig) -> JsonlProcess:
        raise NotImplementedError

    def terminate(self, handle: JsonlProcess) -> Json:
        return {
            "ok": True,
            "launcher": self.mode,
            "process": _terminate_process(handle),
            "scheduler": {"status": "not_applicable"},
        }


class DirectLauncher(Launcher):
    mode = "direct"

    def start(self, cfg: LaunchConfig) -> JsonlProcess:
        cmd = _loop_cmd(cfg)
        cfg.logger.stdio(cfg.alias, "launcher.direct.start", True,
                         backend=cfg.backend, launcher=self.mode,
                         argv_hash=argv_hash(cmd))
        proc = JsonlProcess.start(
            cmd,
            runtime=cfg.runtime,
            logger=cfg.logger,
            log_context={
                "alias": cfg.alias,
                "backend": cfg.backend,
                "launcher": self.mode,
            },
            env=cfg.env,
        )
        proc.job_name = None
        proc.job_id = None
        return proc


class ScheduledLauncher(Launcher):
    """Shared launcher for schedulers that own a job allocation."""

    codec: SchedulerCodec

    def _options(self, cfg: LaunchConfig) -> SchedulerOptions:
        raise NotImplementedError

    def _argv(
        self,
        command: list[str],
        options: SchedulerOptions,
    ) -> list[str]:
        raise NotImplementedError

    def _cancel(
        self,
        handle: JsonlProcess,
        *,
        job_id: str | None,
        job_name: str | None,
        alias: str | None,
    ) -> Json:
        raise NotImplementedError

    def _log_start(
        self,
        cfg: LaunchConfig,
        submission: ResolvedSubmission,
    ) -> None:
        raise NotImplementedError

    def _resolve(
        self,
        command: list[str],
        options: SchedulerOptions,
    ) -> ResolvedSubmission:
        return ResolvedSubmission(
            argv=self._argv(command, options),
            queue=options.queue,
            resource=options.resource,
            effective_bsub_args=options.bsub_args,
            effective_salloc_args=options.salloc_args,
        )

    def start(self, cfg: LaunchConfig) -> JsonlProcess:
        cmd = wrap_environment_command(
            _loop_cmd(cfg),
            protocol=(
                "xdebug-stdio-loop"
                if cfg.backend == "xdebug"
                else "xcov-stdio-loop"
            ),
            environment_fingerprint=cfg.lsf_environment_fingerprint,
        )
        options = self._options(cfg)
        submission = self._resolve(cmd, options)
        argv = submission.argv
        self._log_start(cfg, submission)
        proc = JsonlProcess.start(
            argv,
            runtime=cfg.runtime,
            logger=cfg.logger,
            log_context={
                "alias": cfg.alias,
                "backend": cfg.backend,
                "launcher": self.mode,
            },
            scheduler=self.codec,
            env=cfg.env,
        )
        proc.job_name = cfg.job_name
        proc.submitted_queue = submission.queue
        proc.submitted_resource = submission.resource
        proc.submitted_bsub_args = submission.effective_bsub_args
        proc.submitted_salloc_args = submission.effective_salloc_args
        proc.submitted_wall_time = cfg.wall_time
        proc.expected_environment_fingerprint = cfg.lsf_environment_fingerprint
        return proc

    def terminate(self, handle: JsonlProcess) -> Json:
        result: Json = {
            "ok": True,
            "launcher": self.mode,
            "process": None,
            "scheduler": {"status": "not_attempted"},
        }
        errors: Json = {}
        try:
            result["process"] = _terminate_process(handle)
        except LauncherTerminationError as exc:
            errors["process"] = exc.result
            result["process"] = exc.result
        jid = getattr(handle, "job_id", None)
        jname = getattr(handle, "job_name", None)
        alias = getattr(handle, "log_alias", None)
        try:
            if jid:
                result["scheduler"] = self._cancel(
                    handle,
                    job_id=jid,
                    job_name=None,
                    alias=alias,
                )
            elif jname:
                result["scheduler"] = self._cancel(
                    handle,
                    job_id=None,
                    job_name=jname,
                    alias=alias,
                )
            else:
                result["scheduler"] = {
                    "ok": False,
                    "status": "job_identity_missing",
                }
                errors["scheduler"] = result["scheduler"]
        except LauncherTerminationError as exc:
            errors["scheduler"] = exc.result
            result["scheduler"] = exc.result
        if errors:
            result["ok"] = False
            result["errors"] = errors
            self._try_log_terminate(handle, False, result)
            raise LauncherTerminationError(
                f"{self.mode.upper()} launcher termination was only partially confirmed",
                result,
            )
        self._try_log_terminate(handle, True, result)
        return result

    def _try_log_terminate(
        self,
        handle: JsonlProcess,
        ok: bool,
        result: Json,
    ) -> None:
        raise NotImplementedError


class LsfLauncher(ScheduledLauncher):
    mode = "lsf"
    codec = LSF_CODEC

    def __init__(self, bsub: BsubRunner) -> None:
        self.bsub = bsub

    def _options(self, cfg: LaunchConfig) -> SchedulerOptions:
        if cfg.salloc_args:
            raise ValueError("salloc_args is not supported by the LSF backend")
        return SchedulerOptions(
            queue=cfg.queue,
            resource=cfg.resource,
            resources=cfg.resources,
            job_name=cfg.job_name,
            wall_time_minutes=cfg.wall_time,
            propagate_environment=cfg.lsf_environment_fingerprint is not None,
            bsub_args=cfg.bsub_args,
        )

    def _resolve(
        self,
        command: list[str],
        options: SchedulerOptions,
    ) -> ResolvedSubmission:
        return self.bsub.resolve(
            command,
            BsubOptions(
                queue=options.queue,
                resource=options.resource,
                resources=options.resources,
                job_name=options.job_name,
                wall_time=options.wall_time_minutes,
                propagate_environment=options.propagate_environment,
                bsub_args=options.bsub_args,
            ),
        )

    def _argv(
        self,
        command: list[str],
        options: SchedulerOptions,
    ) -> list[str]:
        return self._resolve(command, options).argv

    def _log_start(
        self,
        cfg: LaunchConfig,
        submission: ResolvedSubmission,
    ) -> None:
        cfg.logger.lsf(cfg.alias, "bsub.start", True,
                       argv_hash=argv_hash(submission.argv),
                       queue=submission.queue,
                       resource=submission.resource,
                       bsub_args=submission.effective_bsub_args,
                       job_name=cfg.job_name,
                       wall_time=cfg.wall_time)
        cfg.logger.lsf(cfg.alias, "launcher.lsf.start", True,
                       backend=cfg.backend, launcher=self.mode,
                       queue=submission.queue,
                       resource=submission.resource,
                       bsub_args=submission.effective_bsub_args,
                       job_name=cfg.job_name, wall_time=cfg.wall_time,
                       argv_hash=argv_hash(submission.argv))

    def _cancel(
        self,
        handle: JsonlProcess,
        *,
        job_id: str | None,
        job_name: str | None,
        alias: str | None,
    ) -> Json:
        return _run_bkill(
            job_id=job_id,
            job_name=job_name,
            alias=alias,
            runtime=handle.runtime,
            logger=handle.logger,
        )

    def _try_log_terminate(
        self,
        handle: JsonlProcess,
        ok: bool,
        result: Json,
    ) -> None:
        handle.logger.try_lsf(
            getattr(handle, "log_alias", None),
            "launcher.lsf.terminate",
            ok,
            result=result,
        )


class SlurmLauncher(ScheduledLauncher):
    mode = "slurm"
    codec = SLURM_CODEC

    def __init__(self, salloc: SallocRunner) -> None:
        self.salloc = salloc

    def _options(self, cfg: LaunchConfig) -> SchedulerOptions:
        if cfg.resource:
            raise ValueError("resource is not supported by the Slurm backend")
        if cfg.bsub_args:
            raise ValueError("bsub_args is not supported by the Slurm backend")
        return SchedulerOptions(
            queue=cfg.queue,
            job_name=cfg.job_name,
            wall_time_minutes=cfg.wall_time,
            salloc_args=cfg.salloc_args,
        )

    def _resolve(
        self,
        command: list[str],
        options: SchedulerOptions,
    ) -> ResolvedSubmission:
        from xverif_loop.slurm.salloc import SallocOptions

        return self.salloc.resolve(
            command,
            SallocOptions(
                queue=options.queue,
                job_name=options.job_name,
                wall_time=options.wall_time_minutes,
                salloc_args=options.salloc_args,
            ),
        )

    def _argv(
        self,
        command: list[str],
        options: SchedulerOptions,
    ) -> list[str]:
        return self._resolve(command, options).argv

    def _log_start(
        self,
        cfg: LaunchConfig,
        submission: ResolvedSubmission,
    ) -> None:
        cfg.logger.slurm(cfg.alias, "salloc.start", True,
                         argv_hash=argv_hash(submission.argv),
                         queue=submission.queue,
                         salloc_args=submission.effective_salloc_args,
                         job_name=cfg.job_name, wall_time=cfg.wall_time)
        cfg.logger.slurm(cfg.alias, "launcher.slurm.start", True,
                         backend=cfg.backend, launcher=self.mode,
                         queue=submission.queue,
                         salloc_args=submission.effective_salloc_args,
                         job_name=cfg.job_name,
                         wall_time=cfg.wall_time,
                         argv_hash=argv_hash(submission.argv))

    def _cancel(
        self,
        handle: JsonlProcess,
        *,
        job_id: str | None,
        job_name: str | None,
        alias: str | None,
    ) -> Json:
        result = _run_scancel(
            job_id=job_id,
            job_name=job_name,
            alias=alias,
            runtime=handle.runtime,
            logger=handle.logger,
        )
        if job_id is not None:
            verification = _verify_slurm_gone(
                job_id=job_id,
                alias=alias,
                runtime=handle.runtime,
                logger=handle.logger,
            )
            result["verification"] = verification
            if verification.get("verified_gone") is False:
                combined = dict(result)
                combined["ok"] = False
                combined["status"] = "still_present"
                raise LauncherTerminationError(
                    "Slurm job is still present after scancel",
                    combined,
                )
        return result

    def _try_log_terminate(
        self,
        handle: JsonlProcess,
        ok: bool,
        result: Json,
    ) -> None:
        handle.logger.try_slurm(
            getattr(handle, "log_alias", None),
            "launcher.slurm.terminate",
            ok,
            result=result,
        )


def build_launcher(runtime: RuntimeConfig) -> Launcher:
    """Construct the launcher selected by one resolved runtime config."""

    if runtime.backend == "lsf":
        return LsfLauncher(
            BsubRunner(
                runtime.lsf_bsub_command,
                default_bsub_args=runtime.lsf_bsub_args,
            )
        )
    if runtime.backend == "slurm":
        return SlurmLauncher(
            SallocRunner(
                runtime.slurm_salloc_command,
                default_salloc_args=runtime.slurm_salloc_args,
            )
        )
    return DirectLauncher()
