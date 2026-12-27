#!/usr/bin/env python3
"""Terminal UX layer: Rich visual tables/spinners/menus with compact token-saving mode."""

from __future__ import annotations

import contextlib
import os
import re
import sys
from dataclasses import dataclass
from typing import Iterator, Sequence

sys.dont_write_bytecode = True

from _common import DiagnosticSummary, format_duration  # noqa: E402


def _ensure_utf8_streams() -> None:
    for stream in (sys.stdout, sys.stderr):
        reconf = getattr(stream, "reconfigure", None)
        if callable(reconf):
            try:
                reconf(encoding="utf-8", errors="replace")
            except Exception:
                pass


_ensure_utf8_streams()

try:
    from rich import box
    from rich.console import Console
    from rich.panel import Panel
    from rich.table import Table
    from rich.text import Text

    HAS_RICH = True
except ImportError:
    HAS_RICH = False


STATUS_STYLES = {
    "PASS": ("bold green", "✔ PASS"),
    "OK": ("bold green", "✔ OK"),
    "FAIL": ("bold red", "✖ FAIL"),
    "WARN": ("bold yellow", "⚠ WARN"),
    "SKIP": ("dim", "• SKIP"),
    "INFO": ("bold cyan", "ℹ INFO"),
    "RUN": ("bold blue", "▸ RUN"),
}

DIAG_LINE_RE = re.compile(
    r"^(.+?):(\d+)(?::(\d+))?:\s*(fatal error|error|warning|note):\s*(.*)$",
    re.IGNORECASE,
)


@dataclass(frozen=True)
class MenuChoice:
    key: str
    label: str
    description: str = ""
    value: str = ""


class TerminalUI:
    """Dual-mode terminal presenter: Rich visual UX for interactive terminals, minimal lines for --compact."""

    def __init__(self, *, compact: bool | None = None, no_color: bool = False) -> None:
        env_compact = os.environ.get("MOSAIC_COMPACT", "").strip().lower() in {
            "1",
            "true",
            "yes",
        }
        self.compact = env_compact if compact is None else compact
        self.no_color = no_color or bool(os.environ.get("NO_COLOR")) or self.compact
        self.is_tty = bool(getattr(sys.stdout, "isatty", lambda: False)())
        if HAS_RICH and not self.compact:
            self.console: Console | None = Console(
                no_color=self.no_color,
                highlight=False,
                soft_wrap=True,
            )
        else:
            self.console = None

    def banner(self, title: str, subtitle: str = "") -> None:
        if self.compact:
            return
        if self.console is not None:
            txt = Text(title, style="bold bright_cyan")
            if subtitle:
                txt.append("  ")
                txt.append(subtitle, style="dim")
            self.console.print(
                Panel(txt, box=box.ROUNDED, border_style="cyan", padding=(0, 1))
            )
        else:
            line = f"=== {title}" + (f" | {subtitle}" if subtitle else "") + " ==="
            print(line)

    def section(self, title: str) -> None:
        if self.compact:
            return
        if self.console is not None:
            self.console.rule(f"[bold cyan]{title}[/bold cyan]", style="dim cyan")
        else:
            print(f"\n--- {title} ---")

    def info(self, message: str) -> None:
        if self.compact:
            return
        if self.console is not None:
            self.console.print(f"[cyan]ℹ[/cyan] {message}")
        else:
            print(f"[info] {message}")

    def ok(self, message: str, duration: float | None = None) -> None:
        suffix = f" ({format_duration(duration)})" if duration is not None else ""
        if self.compact:
            print(f"OK {message}{suffix}")
            return
        if self.console is not None:
            dur_str = (
                f" [dim]({format_duration(duration)})[/dim]"
                if duration is not None
                else ""
            )
            self.console.print(f"[bold green]✔[/bold green] {message}{dur_str}")
        else:
            print(f"[PASS] {message}{suffix}")

    def warn(self, message: str) -> None:
        if self.compact:
            print(f"WARN {message}")
            return
        if self.console is not None:
            self.console.print(f"[bold yellow]⚠[/bold yellow] {message}")
        else:
            print(f"[WARN] {message}")

    def error(self, message: str) -> None:
        if self.compact:
            print(f"ERROR {message}", file=sys.stderr)
            return
        if self.console is not None:
            ErrConsole = Console(
                stderr=True, no_color=self.no_color, highlight=False, soft_wrap=True
            )
            ErrConsole.print(f"[bold red]✖[/bold red] {message}")
        else:
            print(f"[FAIL] {message}", file=sys.stderr)

    @contextlib.contextmanager
    def status(self, label: str) -> Iterator[None]:
        if self.compact or self.console is None or not self.is_tty:
            if not self.compact:
                if self.console is not None:
                    self.console.print(f"[bold blue]▸[/bold blue] {label}")
                else:
                    print(f">> {label}", flush=True)
            yield
            return
        with self.console.status(f"[bold cyan]{label}[/bold cyan]", spinner="dots"):
            yield

    def table(
        self,
        columns: Sequence[tuple[str, str]],
        rows: Sequence[Sequence[str]],
        *,
        title: str = "",
    ) -> None:
        """Render a styled table. `columns` is a list of (header, justify='left'|'right'|'center')."""
        if self.compact:
            for row in rows:
                print(" | ".join(str(cell) for cell in row))
            return

        if self.console is not None:
            tbl = Table(
                title=title or None,
                title_style="bold cyan",
                box=box.ROUNDED,
                border_style="dim cyan",
                header_style="bold bright_white",
                pad_edge=True,
            )
            for header, justify in columns:
                tbl.add_column(header, justify=justify)  # type: ignore[arg-type]
            for row in rows:
                styled_cells = [self._style_cell(str(cell)) for cell in row]
                tbl.add_row(*styled_cells)
            self.console.print(tbl)
            return

        if title:
            print(f"\n{title}")
        widths = [len(col[0]) for col in columns]
        for row in rows:
            for idx, cell in enumerate(row):
                widths[idx] = max(widths[idx], len(str(cell)))
        header_line = "  ".join(
            col[0].ljust(widths[i]) for i, col in enumerate(columns)
        )
        print(header_line)
        print("  ".join("-" * w for w in widths))
        for row in rows:
            parts = []
            for idx, cell in enumerate(row):
                s = str(cell)
                just = columns[idx][1]
                parts.append(
                    s.rjust(widths[idx]) if just == "right" else s.ljust(widths[idx])
                )
            print("  ".join(parts))

    def _style_cell(self, cell: str) -> Text | str:
        upper = cell.strip().upper()
        if upper in STATUS_STYLES:
            style, badge = STATUS_STYLES[upper]
            return Text(badge, style=style)
        return cell

    def print_diagnostics(
        self, diag: DiagnosticSummary, *, show_warnings: bool = True
    ) -> None:
        """Render compiler/linker/gate diagnostics cleanly."""
        if diag.errors:
            for line in diag.errors:
                self._print_diag_line(line, is_error=True)
        elif diag.raw_tail:
            for line in diag.raw_tail:
                print(line, file=sys.stderr)

        if show_warnings and diag.warnings and not self.compact:
            for line in diag.warnings:
                self._print_diag_line(line, is_error=False)

    def _print_diag_line(self, line: str, *, is_error: bool) -> None:
        if self.compact or self.console is None:
            print(line, file=sys.stderr if is_error else sys.stdout)
            return

        match = DIAG_LINE_RE.match(line)
        out = Console(
            stderr=is_error, no_color=self.no_color, highlight=False, soft_wrap=True
        )
        if not match:
            style = "bold red" if is_error else "yellow"
            out.print(Text(line, style=style))
            return

        filepath, lineno, colno, kind, msg = match.groups()
        loc = f"{filepath}:{lineno}" + (f":{colno}" if colno else "")
        kind_style = "bold red" if "error" in kind.lower() else "bold yellow"
        txt = Text()
        txt.append(loc, style="bold bright_cyan")
        txt.append(": ")
        txt.append(f"{kind}: ", style=kind_style)
        txt.append(msg, style="white")
        out.print(txt)


def interactive_select(
    ui: TerminalUI,
    prompt_title: str,
    choices: Sequence[MenuChoice],
    *,
    default_index: int = 0,
) -> MenuChoice | None:
    """Interactive terminal menu using arrow keys / hotkeys on Windows & POSIX TTYs, with input() fallback."""
    if not choices:
        return None

    can_raw_tty = sys.stdin.isatty() and sys.stdout.isatty() and not ui.compact
    if can_raw_tty and os.name == "nt":
        try:
            import msvcrt

            return _select_windows_msvcrt(
                ui, prompt_title, choices, default_index, msvcrt
            )
        except Exception:
            pass

    return _select_fallback_prompt(ui, prompt_title, choices, default_index)


def _select_windows_msvcrt(
    ui: TerminalUI,
    prompt_title: str,
    choices: Sequence[MenuChoice],
    default_index: int,
    msvcrt_mod: object,
) -> MenuChoice | None:
    idx = max(0, min(default_index, len(choices) - 1))
    key_map = {c.key.lower(): i for i, c in enumerate(choices) if c.key}

    if ui.console is not None:
        ui.console.print(
            f"\n[bold bright_cyan]{prompt_title}[/bold bright_cyan] [dim](↑/↓ move, Enter select, hotkey, Esc/q cancel)[/dim]"
        )
    else:
        print(f"\n{prompt_title} (Up/Down, Enter, hotkey, Esc/q):")

    rendered_lines = len(choices)

    def render(first: bool = False) -> None:
        if not first:
            sys.stdout.write(f"\x1b[{rendered_lines}A")
        for i, item in enumerate(choices):
            active = i == idx
            pointer = "❯" if active else " "
            key_badge = f"[{item.key}]"
            desc = f" — {item.description}" if item.description else ""
            if active and not ui.no_color:
                line = f"\x1b[2K  \x1b[1;36m{pointer} {key_badge:<4} {item.label}\x1b[0m\x1b[2m{desc}\x1b[0m\n"
            elif not ui.no_color:
                line = f"\x1b[2K    \x1b[36m{key_badge:<4}\x1b[0m {item.label}\x1b[2m{desc}\x1b[0m\n"
            else:
                line = f"\x1b[2K  {pointer} {key_badge:<4} {item.label}{desc}\n"
            sys.stdout.write(line)
        sys.stdout.flush()

    render(first=True)
    getwch = getattr(msvcrt_mod, "getwch")
    while True:
        ch = getwch()
        if ch in ("\r", "\n"):
            return choices[idx]
        if ch in ("\x03", "\x1b") or ch.lower() == "q":
            if "q" in key_map and ch.lower() == "q":
                return choices[key_map["q"]]
            return None
        if ch in ("\x00", "\xe0"):
            arrow = getwch()
            if arrow == "H":  # Up
                idx = (idx - 1) % len(choices)
                render()
            elif arrow == "P":  # Down
                idx = (idx + 1) % len(choices)
                render()
            continue
        low = ch.lower()
        if low in key_map:
            idx = key_map[low]
            render()
            return choices[idx]


def _select_fallback_prompt(
    ui: TerminalUI,
    prompt_title: str,
    choices: Sequence[MenuChoice],
    default_index: int,
) -> MenuChoice | None:
    if ui.console is not None:
        ui.console.print(f"\n[bold bright_cyan]{prompt_title}[/bold bright_cyan]")
        for item in choices:
            desc = f" [dim]— {item.description}[/dim]" if item.description else ""
            ui.console.print(f"  [cyan][{item.key}][/cyan] {item.label}{desc}")
    else:
        print(f"\n{prompt_title}")
        for item in choices:
            desc = f" - {item.description}" if item.description else ""
            print(f"  [{item.key}] {item.label}{desc}")

    default_key = choices[default_index].key
    try:
        raw = input(f"Select [{default_key}] (q to cancel): ").strip().lower()
    except (EOFError, KeyboardInterrupt):
        print()
        return None
    if not raw:
        return choices[default_index]
    for item in choices:
        if item.key.lower() == raw or item.value.lower() == raw:
            return item
    if raw == "q":
        return None
    return None
