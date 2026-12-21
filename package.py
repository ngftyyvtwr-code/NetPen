"""Package NetPen 1.3.4 release and source archives without touching older releases."""
from pathlib import Path
import hashlib
import json
import os
import shutil
import sys
import zipfile

root = Path(__file__).resolve().parent
os.chdir(root)
out = (root.parents[2] / 'outputs').resolve()
base = out / 'NetPen-1.2-unoptimized'
version = '1.3.5'


def sha(b):
    return hashlib.sha256(b).hexdigest()


def files(folder):
    folder = Path(folder)
    return [p for p in folder.rglob('*') if p.is_file()]


def write_zip(path, contents, prefix):
    with zipfile.ZipFile(path, 'w', compression=zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for name in sorted(contents):
            assert not name.startswith('/') and '..' not in Path(name).parts
            z.writestr(prefix + '/' + name, contents[name])
    with zipfile.ZipFile(path) as z:
        assert z.testzip() is None
        assert len(contents) == len(z.namelist())
        for name, body in contents.items():
            assert z.read(prefix + '/' + name) == body
    print(path.name, len(contents), 'files', path.stat().st_size, 'bytes', sha(path.read_bytes()))


def release():
    assert base.is_dir(), '未找到未优化备份目录: ' + str(base)
    c = {p.relative_to(base).as_posix(): p.read_bytes() for p in files(base)}

    runtime_hashes = json.loads(Path('packaging/runtime-hashes.json').read_text(encoding='utf8'))
    # 原样保留的 1.2 运行时组件与扩展 CRX
    for p in files('packaging/runtime'):
        rel = p.relative_to('packaging/runtime').as_posix()
        c[rel] = p.read_bytes()
    for rel, expected in runtime_hashes.items():
        assert rel in c, rel
        assert sha(c[rel]) == expected, f'intact runtime component changed: {rel}'

    # 1.3.4 重新编译的主程序
    for exe in ['NetPenApp.exe', 'NetPenUI.exe', 'NetPenRelay.exe', 'WinDivert.dll']:
        c[exe] = (Path('bin') / exe).read_bytes()
    assert sha(c['WinDivert.dll']) == runtime_hashes['WinDivert.dll']

    # 最新扩展源文件（CRX 来自 runtime，保持原样）
    for p in files('extension'):
        c['extension/' + p.relative_to('extension').as_posix()] = p.read_bytes()
    assert len(c['extension/NetPen-SiteSplit.crx']) > 10000

    # 最新启动与服务脚本（enable-driver 来自 runtime，保持原样）
    for p in files('launchers'):
        c[p.relative_to('launchers').as_posix()] = p.read_bytes()

    c['README.md'] = Path('README.md').read_bytes()
    c['TESTS.md'] = Path('TESTS.md').read_bytes()
    for doc in ('LICENSE', 'NOTICE', 'THIRD_PARTY_NOTICES.md'):
        c[doc] = Path(doc).read_bytes()
    c['licenses/WinDivert-LICENSE.txt'] = Path('third_party/WinDivert/LICENSE').read_bytes()
    assert b'Apache License' in c['LICENSE'] and b'Version 2.0' in c['LICENSE']
    assert b'GNU Lesser General Public License' in c['licenses/WinDivert-LICENSE.txt']

    def has(data, text):
        return any(text.encode(enc) in data for enc in ('utf-8', 'utf-16-le'))

    assert b'--selftest-policy' in c['NetPenRelay.exe'] and b'--check-rules' in c['NetPenRelay.exe']
    assert has(c['NetPenRelay.exe'], 'NetPenPrompt') and has(c['NetPenRelay.exe'], 'NetPenApp.exe')
    assert has(c['NetPenApp.exe'], 'NetPenPrompt') and has(c['NetPenApp.exe'], 'NetPenRelay.exe')
    assert has(c['NetPenApp.exe'], '@default') and has(c['NetPenUI.exe'], '@default')

    c['SHA256SUMS.txt'] = ''.join(
        f'{sha(c[name])}  {name}\r\n' for name in sorted(c) if name != 'SHA256SUMS.txt'
    ).encode()

    rel_dir = out / f'NetPen-{version}'
    rel_dir.mkdir(parents=True, exist_ok=True)
    for child in list(rel_dir.iterdir()):
        if child.is_dir():
            shutil.rmtree(child)
        else:
            child.unlink()
    for name, body in c.items():
        p = rel_dir / name
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(body)
    print('release dir', rel_dir, len(c), 'files')
    zip_path = out / f'NetPen-{version}-Windows-x64.zip'
    write_zip(zip_path, c, 'NetPen')
    with zipfile.ZipFile(zip_path) as z:
        for name, body in c.items():
            assert z.read('NetPen/' + name) == body
            assert (rel_dir / name).read_bytes() == body
    assert (out / 'NetPen-1.3').is_dir(), 'previous 1.3 release missing'
    assert (out / 'NetPen-1.3.1').is_dir(), 'previous 1.3.1 release missing'
    assert (out / 'NetPen-1.3.2').is_dir(), 'previous 1.3.2 release missing'
    assert (out / 'NetPen-1.3.3').is_dir(), 'previous 1.3.3 release missing'
    assert (out / 'NetPen-1.3.4').is_dir(), 'previous 1.3.4 release missing'
    assert base.is_dir(), 'unoptimized backup missing'


def source():
    c = {
        'README.md': Path('README.md').read_bytes(),
        'TESTS.md': Path('TESTS.md').read_bytes(),
        'LICENSE': Path('LICENSE').read_bytes(),
        'NOTICE': Path('NOTICE').read_bytes(),
        'THIRD_PARTY_NOTICES.md': Path('THIRD_PARTY_NOTICES.md').read_bytes(),
        'build.cmd': Path('build.cmd').read_bytes(),
        'run_checks.py': Path('run_checks.py').read_bytes(),
        'package.py': Path('package.py').read_bytes(),
        'rules.example.txt': Path('launchers/rules.example.txt').read_bytes(),
    }
    allowed = {'.cpp', '.h', '.c', '.ico', '.rc', '.js', '.md', '.txt', '.ps1', '.cmd',
               '.css', '.html', '.json', '.png'}
    folders = ['desktop', 'web', 'extension', 'shared', 'launchers', 'backend',
               'third_party/WinDivert', 'native-tests', 'web-api-tests', 'web-tests',
               'ext-tests', 'launcher-tests', 'results']
    for folder in folders:
        for p in files(folder):
            if '__pycache__' in p.parts or 'pack-check' in p.parts:
                continue
            if folder == 'results':
                if p.suffix.lower() not in {'.txt', '.json'} or p.name == 'live-statistics.txt':
                    continue
            elif folder == 'third_party/WinDivert':
                if p.name not in {'LICENSE', 'README', 'VERSION'} and p.suffix.lower() not in {'.h', '.lib', '.dll', '.txt'}:
                    continue
            else:
                if p.suffix.lower() not in allowed:
                    continue
                if folder == 'backend' and p.suffix.lower() == '.md':
                    continue
                if p.name in ('full_run.txt', 'full_run_1.3.txt'):
                    continue
            c[p.as_posix()] = p.read_bytes()
    for n, d in c.items():
        if n == 'package.py':
            continue
        assert b'\\Users\\shark\\' not in d and b'NetPenTest123' not in d, n
    zip_path = out / f'NetPen-{version}-Source.zip'
    write_zip(zip_path, c, f'NetPen-{version}-Source')


if __name__ == '__main__':
    if '--source' in sys.argv:
        source()
    else:
        release()