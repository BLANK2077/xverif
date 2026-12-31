"""LSF scheduler codec shared by the loop protocol and launcher."""

from __future__ import annotations

from xverif_loop.sessions.scheduler import SchedulerCodec, SchedulerOptions

from .bsub import (
    BsubOptions,
    BsubRunner,
    is_lsf_scheduler_framing,
    parse_lsf_job_id,
)


LSF_CODEC = SchedulerCodec(
    name="lsf",
    parse_job_id=parse_lsf_job_id,
    is_framing=is_lsf_scheduler_framing,
)


class LsfAdapter:
    """Build ``bsub`` argv for one managed loop process."""

    name = "lsf"
    supports_resource = True

    def __init__(self, bsub: BsubRunner) -> None:
        self.bsub = bsub

    def submit_argv(
        self,
        command: list[str],
        options: SchedulerOptions,
    ) -> list[str]:
        return self.bsub.build(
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
