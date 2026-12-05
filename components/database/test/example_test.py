from pathlib import Path
import subprocess
import sys
import tempfile

with tempfile.TemporaryDirectory(prefix="openember-database-example-") as directory:
    path = str(Path(directory) / "state" / "app.db")
    for expected in ("1", "2"):
        result = subprocess.run([sys.argv[1], path], check=True, capture_output=True, text=True)
        assert result.stdout.strip() == expected, result.stdout
