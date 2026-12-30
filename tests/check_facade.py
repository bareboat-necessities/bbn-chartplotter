"""Enforce SDK and reference application include boundaries on every platform."""
from pathlib import Path
import re

src = Path(__file__).resolve().parents[1] / 'src'
public = src / 'facade/include'
application = [src / name for name in ('app', 'ui', 'ui_widgets')]
includes = re.compile(r'^\s*#\s*include\s*([<"])([^>"]+)[>"]', re.MULTILINE)
errors = []
for root in [public, *application]:
    for path in root.rglob('*'):
        if path.suffix not in ('.h', '.hpp', '.cpp', '.cc', '.inl', '.inc'):
            continue
        for delimiter, name in includes.findall(path.read_text(encoding='utf-8')):
            if delimiter == '"':
                target = (path.parent / name).resolve()
                allowed = [public] if root == public else application
                valid = target.is_file() and any(target.is_relative_to(folder) for folder in allowed)
            elif name.startswith('chart_api/chart/'):
                target = (public / name).resolve()
                valid = target.is_file() and target.is_relative_to(public)
            else:
                valid = not (src / name).exists() and '..' not in Path(name).parts
            if root == public and 'adapters' not in path.parts:
                valid &= not name.lower().startswith(('sdl', 'vulkan', 'sqlite', 'adapters/','chart_api/chart/adapters/'))
            if not valid:
                errors.append(f'{path.relative_to(src)} includes {name}')
for path in (src / 'facade').rglob('*'):
    if path.suffix not in ('.cpp', '.hpp', '.h', '.inc'):
        continue
    for _, name in includes.findall(path.read_text(encoding='utf-8')):
        for base in (path.parent, src):
            target = (base / name).resolve()
            if any(target.is_relative_to(folder) for folder in application):
                errors.append(f'{path.relative_to(src)} depends on host code {name}')
                break
if errors:
    raise SystemExit('\n'.join(errors))
print('Public headers and application include boundaries passed')

# Use the same recognized spellings as the executable smoke test. Require
# both directions so removed options cannot survive in the reference table.
flags = set(re.findall(r'\bargument == "(-{1,2}[^"]+)"',
                       (src / 'app/cli/options.cpp').read_text(encoding='utf-8')))
flags.update(re.findall(r'\barg\s*==\s*"(--[a-z0-9-]+)"',
                        (src / 'packs/manager.cpp').read_text(encoding='utf-8')))
flags.update(re.findall(r'"(--grib(?:-[a-z]+)?)"', (src / "app/cli/weather.cpp").read_text(encoding="utf-8")))
for parser in ('app/cli/routing.cpp', 'app/main.cpp'):
    flags.update(re.findall(r'\b(?:arg|action|input)\s*==\s*"(--[a-z0-9-]+)"',
                            (src / parser).read_text(encoding='utf-8')))
mapping = (src.parent / 'docs/facade/cli-api-mapping.md').read_text(encoding='utf-8')
documented = set(re.findall(r'`(-{1,2}[a-z0-9-]*)`', mapping))
if flags != documented:
    raise SystemExit(f'Missing CLI mapping {sorted(flags - documented)}, obsolete {sorted(documented - flags)}')
print(f'Checked {len(flags)} CLI spellings including the separator')
