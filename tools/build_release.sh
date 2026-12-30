#!/bin/bash
# The build itself is in build_release.py, which also runs on Windows.
exec python3 "$(dirname "$0")/build_release.py"
