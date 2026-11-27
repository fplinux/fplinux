# SPDX-License-Identifier: GPL-2.0-only
"""Dispatch preparation and analysis while retaining each context's lifetime."""

from __future__ import annotations

import argparse

from fplinux_cli.build.process import report_stage
from fplinux_cli.common import fail
from fplinux_cli.manifests.identity import BUILD_TYPES
from fplinux_cli.manifests.platforms import load_platform
from fplinux_cli.manifests.targets import load_target
from fplinux_cli.reporting.run import RunReporter

from .analysis import analysis_defconfig, check_one_context, context_object_count, record_text
from .contexts import context_label, load_sources, target_context, target_profiles
from .workers import _context_worker_command, _run_context_processes


def sparse_groups(
    contexts: tuple[tuple[str, str | None], ...], *, build_type: str
) -> dict[str, tuple[str, ...]]:
    """Assign each actual platform/configuration group to one analyzer context."""
    groups: dict[tuple[str | None, str, str, str, str, bytes], list[str]] = {}
    for target, profile in contexts:
        config = load_target(target, profile, build_type=build_type)
        platform = load_platform(config["platform"])
        linux = platform["linux"]
        key = (
            profile,
            config["platform"],
            linux["source_lock"],
            linux["arch"],
            linux["analysis_cross_compile"],
            analysis_defconfig(target, config, platform),
        )
        groups.setdefault(key, []).append(target)
    assignments: dict[str, tuple[str, ...]] = {target: () for target, _profile in contexts}
    for members in groups.values():
        assignments[members[0]] = tuple(members)
    return assignments


def prepare_contexts(
    reporter: RunReporter | None, profile: str | None = None, *, build_type: str = "release"
) -> None:
    """Populate default contexts or one explicitly selected profile."""
    sources = load_sources()
    for target, selected in target_profiles(profile):
        label = context_label(target, selected)
        with report_stage(reporter, f"prepare-{label}"):
            _config, _platform, _source, prepared_linux = target_context(
                sources, target, selected, build_type=build_type
            )
            record_text(f"sparse context: ready ({label}, {prepared_linux.linux_recipe[:16]})\n")


def check_contexts(
    reporter: RunReporter | None,
    profile: str | None = None,
    *,
    jobs: int = 1,
    build_type: str = "release",
) -> None:
    """Run sparse through Kbuild for default or explicitly selected contexts."""
    if jobs < 1:
        message = "kernel check failed: jobs must be positive"
        fail(message)
    contexts = target_profiles(profile)
    if reporter is not None and reporter.verbose and jobs > 1:
        message = "kernel check failed: --verbose cannot use more than one job"
        fail(message)
    assignments = sparse_groups(contexts, build_type=build_type) if len(contexts) > 1 else {}
    if len(contexts) == 1 or (jobs == 1 and (reporter is None or reporter.verbose)):
        sources = load_sources()
        checked = sum(
            check_one_context(
                reporter,
                sources,
                target,
                selected,
                build_type=build_type,
                sparse_peers=assignments.get(target),
            )
            for target, selected in contexts
        )
        print(f"sparse: OK ({checked} kernel C objects total)")
        return

    def command_for(target: str, selected: str | None) -> list[str]:
        return _context_worker_command(
            target, selected, build_type=build_type, sparse_peers=assignments[target]
        )

    _run_context_processes(contexts, jobs, command_for=command_for)
    checked = sum(
        context_object_count(
            target, selected, build_type=build_type, sparse_peers=assignments[target]
        )
        for target, selected in contexts
        if assignments[target]
    )
    print(f"sparse: OK ({checked} kernel C objects total)")


def main() -> None:
    """Dispatch the internal preparation or offline analysis phase."""
    parser = argparse.ArgumentParser()
    parser.add_argument("phase", choices=("prepare", "check"))
    parser.add_argument("--profile")
    parser.add_argument("--build-type", choices=BUILD_TYPES, default="release")
    parser.add_argument("--jobs", type=int, default=1)
    parser.add_argument("--context-target", help=argparse.SUPPRESS)
    parser.add_argument("--sparse-peer", action="append", help=argparse.SUPPRESS)
    parser.add_argument("--skip-sparse", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    if args.context_target is not None:
        if args.phase != "check" or args.jobs != 1:
            parser.error("--context-target requires check --jobs 1")
        if args.skip_sparse and args.sparse_peer:
            parser.error("--skip-sparse cannot be combined with --sparse-peer")
        context = (args.context_target, args.profile)
        if context not in target_profiles(args.profile):
            parser.error(f"invalid kernel context: {context_label(*context)}")
        label = context_label(*context)
        reporter = RunReporter.from_environment("check", f"kernel-context-{label}")
        peers = () if args.skip_sparse else tuple(args.sparse_peer) if args.sparse_peer else None
        check_one_context(
            reporter, load_sources(), *context, build_type=args.build_type, sparse_peers=peers
        )
        return

    if args.sparse_peer or args.skip_sparse:
        parser.error("Sparse worker options require --context-target")
    reporter = RunReporter.from_environment("check", f"kernel-{args.phase}")
    if args.phase == "prepare":
        if args.jobs != 1:
            parser.error("--jobs is supported only by the check phase")
        prepare_contexts(reporter, args.profile, build_type=args.build_type)
    else:
        check_contexts(reporter, args.profile, jobs=args.jobs, build_type=args.build_type)
