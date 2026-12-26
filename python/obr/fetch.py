"""Download LOBSTER's public sample files into a local data directory.

The files are not part of this repository: LOBSTER publishes no licence for
the samples, so each user fetches them from the official site.
"""

from __future__ import annotations

import hashlib
import io
import urllib.request
import zipfile
from pathlib import Path, PurePosixPath

BASE_URL = "https://php.lobsterdata.com/info/sample"
DATE = "2012-06-21"
TICKERS = ("AAPL", "AMZN", "GOOG", "INTC", "MSFT")
MAX_UNZIPPED = 1 << 30


def sample_url(ticker: str, levels: int = 10) -> str:
    return f"{BASE_URL}/LOBSTER_SampleFile_{ticker}_{DATE}_{levels}.zip"


def extract_csv(blob: bytes, out: Path) -> list[Path]:
    """Write the CSV members of a zip into `out`, ignoring any directory part."""
    written = []
    out.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(io.BytesIO(blob)) as z:
        members = [m for m in z.infolist() if m.filename.endswith(".csv")]
        if sum(m.file_size for m in members) > MAX_UNZIPPED:
            raise ValueError("archive is larger than expected")
        for m in members:
            target = out / PurePosixPath(m.filename.replace("\\", "/")).name
            target.write_bytes(z.read(m))
            written.append(target)
    return written


def fetch(ticker: str, out: str | Path) -> dict:
    if ticker not in TICKERS:
        raise ValueError(f"no public sample for {ticker}; choose from {', '.join(TICKERS)}")
    url = sample_url(ticker)
    with urllib.request.urlopen(url, timeout=120) as r:  # noqa: S310 (fixed https host)
        blob = r.read()
    files = extract_csv(blob, Path(out))
    return {
        "ticker": ticker,
        "url": url,
        "sha256": hashlib.sha256(blob).hexdigest(),
        "files": [str(f) for f in files],
    }
