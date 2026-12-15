"""Read the four version macros shared by the library and its examples."""
from pathlib import Path
import re


def header_version(path: Path) -> str:
    pattern = r'^[ \t]*#[ \t]*define[ \t]+XRT_VERSION_(MAJOR|MINOR|PATCH|TEXT)\b(.*)$'
    values = {}
    for field, value in re.findall(pattern, path.read_text(encoding='utf-8'), re.M):
        if field in values:
            raise ValueError(f'duplicate XRT_VERSION_{field} in {path}')
        values[field] = value.strip()
    parts = [values.get(field, '') for field in ('MAJOR', 'MINOR', 'PATCH')]
    if not all(re.fullmatch(r'0|[1-9][0-9]*', part) for part in parts):
        raise ValueError(f'missing or invalid numeric version in {path}')
    base = re.escape('.'.join(parts))
    suffix = r'[0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*'
    match = re.fullmatch(rf'"({base}(?:-{suffix})?(?:\+{suffix})?)"', values.get('TEXT', ''))
    if not match:
        raise ValueError(f'XRT_VERSION_TEXT must match the numeric version in {path}')
    return match[1]
