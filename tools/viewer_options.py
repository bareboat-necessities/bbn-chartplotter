"""Options for interactive replays against current and pre-wizard viewers."""

from functools import lru_cache
import subprocess


@lru_cache(maxsize=None)
def viewer_options(binary):
    # Comparison jobs can run an older baseline that rejects --skip-setup.
    help_text = subprocess.check_output([binary, "--help"], timeout=15)
    return ("--skip-setup",) if b"--skip-setup" in help_text else ()
