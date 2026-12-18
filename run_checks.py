"""NetPen isolated regression suite. No real service installation or driver loading.
Run with Python 3.10+, MSVC x64, PowerShell, Node, Playwright and Microsoft Edge.
The only network tests use the local loopback interface or a temporary browser profile.
"""
import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import re
import shutil
import subprocess as sp
import sys
import time

root = Path(__file__).resolve().parent
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--release', type=Path, help='Use executables, launchers and extension from this extracted release')
parser.add_argument('--skip-build', action='store_true', help='Skip the product build. Native tests are still compiled.')
parser.add_argument('--no-browser', action='store_true', help='Skip tests requiring Playwright and Edge')
parser.add_argument('--stress', type=int, default=1, metavar="N", help='Repeat the relay loopback test N times in total')
args = parser.parse_args()
if not __debug__ or sys.version_info < (3, 10) or sys.platform != 'win32':
    parser.error('Run on Windows with Python 3.10+ and assertions enabled.')
if not 1 <= args.stress <= 100:
    parser.error('--stress must be 1..100')
env = {**os.environ, 'PYTHONUTF8': '1', 'PYTHONIOENCODING': 'utf-8'}
for key in ('NETPEN_PREVIEW_FIXTURE', 'PYTHONOPTIMIZE', 'TEST_BROWSER'):
    env.pop(key, None)
node = shutil.which('node')
ps = shutil.which('pwsh') or shutil.which('powershell')
if not ps or not node:
    parser.error('PowerShell and Node.js must be available on PATH.')
mods = Path(node).parent.parent / 'node_modules'
if (mods / 'playwright').is_dir():
    env['NODE_PATH'] = str(mods) + os.pathsep + env.get('NODE_PATH', '')
exe = args.release.resolve(strict=True) if args.release else root / 'bin'
extension = exe / 'extension' if args.release else root / 'extension'
scripts = exe if args.release else root / 'launchers'
logs = root / 'results'
logs.mkdir(exist_ok=True)
summary = {'completed': False, 'release': bool(args.release), 'browser': not args.no_browser,
           'loopback_runs': args.stress, 'files': {}, 'checks': []}


def record():
    (logs / 'summary.json').write_text(json.dumps(summary, indent=2) + '\n', encoding='utf8')


def run(name, cmd, limit=120):
    print('Checking', name, flush=True)
    start = time.monotonic()
    p = sp.run([str(s) for s in cmd], cwd=root, env=env, capture_output=True, timeout=limit,
               creationflags=sp.CREATE_NO_WINDOW)
    text = (p.stdout + p.stderr).decode('utf8', 'replace')
    text = text.replace(str(root), '.').replace(str(exe), '<release>')
    text = re.sub(r'(?i)127\.0\.0\.1:\d{4,5}/', '127.0.0.1:<port>/', text)
    text = re.sub(r'(?i)[A-Z]:\\Users\\[^\\/\r\n]+\\', r'<profile>\\', text)
    lines = [s.rstrip() for s in text.splitlines() if s.strip()]
    if name == 'ext-popup' and not p.returncode:
        lines = [s for s in lines if s.startswith(('PASS', 'Popup '))]
    (logs / (name + '.txt')).write_text('\n'.join(lines) + '\n', encoding='utf8')
    summary['checks'].append({'id': name, 'exit': p.returncode,
                              'pass_lines': sum(bool(re.match(r'^\s*PASS\b', s)) for s in lines),
                              'seconds': round(time.monotonic() - start, 2)})
    record()
    if p.returncode:
        print(text[-3000:], flush=True)
        raise SystemExit(f"{name} failed with exit {p.returncode}. See results/{name}.txt")
    print(' ', (lines[-1][:190] if lines else 'exit 0'), flush=True)


record()
if not args.skip_build:
    run('build', [root / 'build.cmd'], 240)
for filename in ('NetPenApp.exe', 'NetPenUI.exe', 'NetPenRelay.exe', 'WinDivert.dll'):
    data = (exe / filename).read_bytes()
    if filename == 'NetPenRelay.exe' and (b'--selftest-policy' not in data or b'--check-rules' not in data):
        raise SystemExit('Missing check-only modes. Refusing to run a legacy relay.')
    summary['files'][filename] = sha256(data).hexdigest()
record()
for test in ('desktop', 'save', 'group', 'accel', 'autostart', 'ask', 'relay'):
    run('native-' + test, [root / 'build.cmd', 'test', test + '_tests.cpp'])
for i in range(2, args.stress + 1):
    run(f'loopback-{i:02d}', [root / 'bin/relay_tests.exe'], 45)
run('relay-policy', [exe / 'NetPenRelay.exe', '--selftest-policy'])
run('relay-rules', [sys.executable, '-B', 'native-tests/check_rules.py', exe / 'NetPenRelay.exe'])
run('cli-options', [sys.executable, '-B', 'native-tests/check_options.py', exe])
for dpi in (96, 120, 144, 192):
    run('native-window-' + str(dpi), [ps, '-NoProfile', '-NonInteractive', '-File', root / 'native-tests/preview.ps1',
                                       '-Exe', exe / 'NetPenApp.exe', '-Dpi', dpi])
run('web-api', [sys.executable, '-B', 'web-api-tests/offline_api.py', exe / 'NetPenUI.exe'])
run('launcher-paths', [sys.executable, '-B', 'launcher-tests/test_paths.py', scripts])
run('installer-input', [sys.executable, '-B', 'launcher-tests/check_config.py', scripts], 180)
run('ext-rules', [node, 'ext-tests/rules.cjs', extension])
if not args.no_browser:
    run('web-mock', [node, 'web-tests/mock.cjs'])
    run('web-browser', [node, 'web-tests/integration.cjs', exe / 'NetPenUI.exe'])
    run('ext-popup', [node, 'ext-tests/popup.cjs', extension])
    run('ext-profile', [node, 'ext-tests/isolated.cjs', extension])
summary['completed'] = True
record()
print(f"Completed all {len(summary['checks'])} selected steps. See results/summary.json.")
