"""aot/overlays.json is current for the owned disc in V82_DISC (.cue).

Skips (exit 77) without the disc; the profile never contains disc content."""
import os
import subprocess
import sys
from pathlib import Path

root = Path(__file__).resolve().parents[1]
disc = os.environ.get('V82_DISC')
if not disc or not Path(disc).exists():
    print('V82_DISC not set; skipping overlay profile check')
    sys.exit(77)
sys.exit(subprocess.call([sys.executable, str(root / 'tools/overlay_profile.py'), '--check', '--cue', disc]))
