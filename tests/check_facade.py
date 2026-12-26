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
            elif name.startswith('bbn/chart/'):
                target = (public / name).resolve()
                valid = target.is_file() and target.is_relative_to(public)
            else:
                valid = not (src / name).exists() and '..' not in Path(name).parts
            if root == public and 'adapters' not in path.parts:
                valid &= not name.lower().startswith(('sdl', 'vulkan', 'sqlite', 'adapters/','bbn/chart/adapters/'))
            if not valid:
                errors.append(f'{path.relative_to(src)} includes {name}')
if errors:
    raise SystemExit('\n'.join(errors))
print('Public headers and application include boundaries passed')
