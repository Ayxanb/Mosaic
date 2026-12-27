#!/usr/bin/env python3
"""Manage isolated warm Git worktrees under out/worktrees/ for parallel contributor/agent sessions."""

from __future__ import annotations

import argparse
import os
import re
import shutil
import sys
from pathlib import Path

sys.dont_write_bytecode = True

from _common import (
    PRESETS,
    ROOT,
    common_repo_root,
    is_preset_configured,
    run_cmd,
)  # noqa: E402
from _ui import TerminalUI  # noqa: E402

SLOT_NAME_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$")
ASSIMP_LIB_REL = Path("engine/vendor/assimp/lib")


def validate_slot_name(slot: str) -> str:
    cleaned = slot.strip()
    if not SLOT_NAME_RE.match(cleaned) or cleaned in {".", ".."}:
        raise ValueError(
            f"Invalid worktree slot name '{slot}'. Use 1..64 ASCII letters, digits, '.', '_', or '-'."
        )
    return cleaned


def worktrees_dir(primary_root: Path) -> Path:
    return primary_root / "out" / "worktrees"


def stage_vendor_libs(primary_root: Path, worktree_path: Path) -> int:
    """Hardlink (or copy) gitignored prebuilt Assimp static libraries into a worktree."""
    src_dir = primary_root / ASSIMP_LIB_REL
    if not src_dir.is_dir():
        return 0
    dst_dir = worktree_path / ASSIMP_LIB_REL
    staged = 0
    for src_file in sorted(src_dir.iterdir()):
        if not src_file.is_file():
            continue
        dst_dir.mkdir(parents=True, exist_ok=True)
        dst_file = dst_dir / src_file.name
        if dst_file.is_file() and dst_file.stat().st_size == src_file.stat().st_size:
            continue
        if dst_file.exists():
            dst_file.unlink()
        try:
            os.link(src_file, dst_file)
        except OSError:
            shutil.copy2(src_file, dst_file)
        staged += 1
    return staged


def worktree_status_info(path: Path) -> tuple[str, int, list[str]]:
    """Return (branch_label, dirty_count, warm_presets) for a worktree directory."""
    branch_res = run_cmd(["git", "rev-parse", "--abbrev-ref", "HEAD"], cwd=path)
    branch = branch_res.stdout.strip() if branch_res.ok else "detached"
    status_res = run_cmd(["git", "status", "--porcelain"], cwd=path)
    dirty = (
        len([ln for ln in status_res.stdout.splitlines() if ln.strip()])
        if status_res.ok
        else 0
    )
    warm = [preset for preset in PRESETS if is_preset_configured(preset, path)]
    return branch, dirty, warm


def cmd_list(primary_root: Path, ui: TerminalUI) -> int:
    rows: list[list[str]] = []
    branch, dirty, warm = worktree_status_info(primary_root)
    rows.append(
        [
            "(primary)",
            branch,
            str(dirty),
            ",".join(warm) if warm else "-",
            primary_root.as_posix(),
        ]
    )
    wt_root = worktrees_dir(primary_root)
    if wt_root.is_dir():
        for child in sorted(
            p for p in wt_root.iterdir() if p.is_dir() and (p / ".git").exists()
        ):
            s_branch, s_dirty, s_warm = worktree_status_info(child)
            rows.append(
                [
                    child.name,
                    s_branch,
                    str(s_dirty),
                    ",".join(s_warm) if s_warm else "-",
                    child.relative_to(primary_root).as_posix(),
                ]
            )
    ui.table(
        [
            ("Slot", "left"),
            ("Branch", "left"),
            ("Modified", "right"),
            ("Warm Presets", "left"),
            ("Path", "left"),
        ],
        rows,
        title="Repository Worktrees",
    )
    return 0


def cmd_ensure(
    primary_root: Path,
    ui: TerminalUI,
    *,
    slot: str,
    branch: str | None,
    base: str,
    force: bool,
) -> int:
    try:
        slot_name = validate_slot_name(slot)
    except ValueError as exc:
        ui.error(str(exc))
        return 1

    target_dir = worktrees_dir(primary_root) / slot_name
    target_branch = branch or f"session/{slot_name}"

    if (target_dir / ".git").exists():
        cur_branch, dirty, warm = worktree_status_info(target_dir)
        if branch or force:
            if dirty > 0 and not force:
                ui.error(
                    f"Worktree '{slot_name}' has {dirty} uncommitted file(s) on '{cur_branch}'. "
                    "Commit/stash them first or pass --force."
                )
                return 1
            checkout_cmd = ["git", "checkout"]
            if force:
                checkout_cmd.append("-f")
            checkout_cmd += ["-B", target_branch, base]
            res = run_cmd(checkout_cmd, cwd=target_dir)
            if not res.ok:
                ui.error(
                    f"Failed to switch worktree '{slot_name}': {res.combined_output.strip()}"
                )
                return 1
            cur_branch = target_branch
        stage_vendor_libs(primary_root, target_dir)
        warm_str = ",".join(warm) if warm else "none"
        ui.ok(
            f"Worktree ready: {target_dir.relative_to(primary_root).as_posix()} "
            f"(branch={cur_branch}, warm_presets={warm_str})"
        )
        return 0

    target_dir.parent.mkdir(parents=True, exist_ok=True)
    add_cmd = ["git", "worktree", "add"]
    if force:
        add_cmd.append("-f")
    add_cmd += ["-B", target_branch, str(target_dir), base]
    res = run_cmd(add_cmd, cwd=primary_root)
    if not res.ok:
        ui.error(f"git worktree add failed: {res.combined_output.strip()}")
        return 1

    staged = stage_vendor_libs(primary_root, target_dir)
    extra = f", staged {staged} vendor lib(s)" if staged else ""
    ui.ok(
        f"Created worktree: {target_dir.relative_to(primary_root).as_posix()} "
        f"(branch={target_branch}{extra})"
    )
    return 0


def cmd_remove(primary_root: Path, ui: TerminalUI, *, slot: str, force: bool) -> int:
    try:
        slot_name = validate_slot_name(slot)
    except ValueError as exc:
        ui.error(str(exc))
        return 1

    target_dir = worktrees_dir(primary_root) / slot_name
    if not target_dir.exists():
        ui.warn(f"Worktree '{slot_name}' does not exist under out/worktrees/.")
        run_cmd(["git", "worktree", "prune"], cwd=primary_root)
        return 0

    if not force and (target_dir / ".git").exists():
        _, dirty, _ = worktree_status_info(target_dir)
        if dirty > 0:
            ui.error(
                f"Worktree '{slot_name}' has {dirty} uncommitted file(s). "
                "Commit/merge your work first or pass --force."
            )
            return 1

    # Remove gitignored nested artifacts (out/, vendor hardlinks) before git worktree remove
    # so git does not complain about untracked ignored directories left inside the worktree.
    for ignored_rel in (Path("out"), ASSIMP_LIB_REL):
        ignored_path = target_dir / ignored_rel
        if ignored_path.exists():
            shutil.rmtree(ignored_path, ignore_errors=True)

    rm_cmd = ["git", "worktree", "remove"]
    if force:
        rm_cmd.append("--force")
    rm_cmd.append(str(target_dir))
    res = run_cmd(rm_cmd, cwd=primary_root)
    if not res.ok:
        if force and target_dir.exists():
            shutil.rmtree(target_dir, ignore_errors=True)
            run_cmd(["git", "worktree", "prune"], cwd=primary_root)
        else:
            ui.error(f"git worktree remove failed: {res.combined_output.strip()}")
            return 1
    else:
        if target_dir.exists():
            shutil.rmtree(target_dir, ignore_errors=True)
        run_cmd(["git", "worktree", "prune"], cwd=primary_root)

    wt_root = worktrees_dir(primary_root)
    for empty in (wt_root, wt_root.parent):
        if empty.is_dir() and not any(empty.iterdir()):
            empty.rmdir()

    ui.ok(f"Removed worktree: out/worktrees/{slot_name}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument(
        "--compact", action="store_true", help="compact single-line output"
    )
    sub = parser.add_subparsers(dest="command")

    sub.add_parser(
        "list", help="list primary tree and active out/worktrees/<slot> sessions"
    )

    ensure_p = sub.add_parser(
        "ensure",
        aliases=["create"],
        help="create or reuse a warm isolated worktree under out/worktrees/<slot>",
    )
    ensure_p.add_argument(
        "slot", help="worktree slot name (e.g. session-1, session-2, feat-ecs)"
    )
    ensure_p.add_argument(
        "--branch", help="branch to create/checkout (default: session/<slot>)"
    )
    ensure_p.add_argument(
        "--base", default="HEAD", help="starting git ref when creating/resetting branch"
    )
    ensure_p.add_argument(
        "--force",
        action="store_true",
        help="discard uncommitted changes if reusing slot",
    )

    remove_p = sub.add_parser(
        "remove", help="remove an isolated worktree under out/worktrees/<slot>"
    )
    remove_p.add_argument("slot", help="worktree slot name to remove")
    remove_p.add_argument(
        "--force",
        action="store_true",
        help="force removal even with uncommitted changes",
    )

    args = parser.parse_args()
    compact = args.compact or not sys.stdout.isatty()
    ui = TerminalUI(compact=compact)
    primary_root = common_repo_root(ROOT)

    command = args.command or "list"
    if command == "list":
        return cmd_list(primary_root, ui)
    if command in {"ensure", "create"}:
        return cmd_ensure(
            primary_root,
            ui,
            slot=args.slot,
            branch=args.branch,
            base=args.base,
            force=args.force,
        )
    if command == "remove":
        return cmd_remove(primary_root, ui, slot=args.slot, force=args.force)
    return 1


if __name__ == "__main__":
    sys.exit(main())
