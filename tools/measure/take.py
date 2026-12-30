"""score.py の譜面を実チップで鳴らして録る。

    py take.py DIR --port COMn --device NAME [--slot 0] [--part PART ...] [--takes 1]

実チップに送るので、走らせる前に台の持ち主に一声かける。

--port は SPFM Light の台の COM ポートか、「RE1:デスクリプション」（RE1 のマザー）。--device は録音の取り込み口の名前の一部。
隣に置いた 2 つのリポジトリの物を使う（場所は --repos で変える）。
    FitomHwIF      build/Release/fitom_hw.dll と chip_waits.json
    openMSX_Y8960  doc/fork/y8960/level/tones-mga.ps1（-RecordOnly で録音だけに使う。48kHz 16bit ステレオ）

DIR に PART_N.wav と PART_N.json（書き込みごとの、予定の時刻と遅れ）を置く。
"""
import argparse
import ctypes
import json
import math
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

import score

HERE = Path(__file__).resolve().parent
RECORDER = 'openMSX_Y8960/doc/fork/y8960/level/tones-mga.ps1'


class Chip:
    def __init__(self, plugin_dir, port, slot):
        self.dll = ctypes.CDLL(str(plugin_dir / 'fitom_hw.dll'))
        H = ctypes.c_void_p
        for name, args, res in (('Init', [ctypes.c_char_p], ctypes.c_int),
                                ('Open', [ctypes.c_char_p, ctypes.POINTER(H)], ctypes.c_int),
                                ('GetClock', [H], ctypes.c_int),
                                ('Write', [H, ctypes.c_uint16, ctypes.c_uint8], ctypes.c_int),
                                ('Reset', [H, ctypes.c_uint], ctypes.c_int),
                                ('Close', [H], None), ('Shutdown', [], None)):
            f = getattr(self.dll, 'HWPlugin_' + name)
            f.argtypes, f.restype = args, res
        kind, where = ('RE1', {'description': port[4:]}) if port.startswith('RE1:') else ('SPFM_LIGHT', {'port': port})
        self.h = H()
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / 'opk.json'
            p.write_text(json.dumps({'rebirth_modules': str(HERE / 'opk_module.json'),
                                     'interfaces': [{'type': kind, **where, 'slots': [{'slot': slot, 'module': 'OPK2'}]}]}),
                         encoding='utf-8')
            self.check('Init', self.dll.HWPlugin_Init(str(p).encode('utf-8')))
        r = self.dll.HWPlugin_Open(json.dumps({'type': kind, 'slot': slot}).encode('utf-8'), ctypes.byref(self.h))
        if r != 0:
            self.dll.HWPlugin_Shutdown()
        self.check('Open', r)
        # /IC は、同じ台のほかのスロットのチップにも効く
        r = self.dll.HWPlugin_Reset(self.h, 1000)
        if r != 0:
            self.close()
        self.check('Reset', r)

    @staticmethod
    def check(name, r):
        if r != 0:
            sys.exit(f'HWPlugin_{name} が {r} を返した')

    def write(self, r, v):
        self.check('Write', self.dll.HWPlugin_Write(self.h, r, v))

    def close(self):
        self.dll.HWPlugin_Close(self.h)
        self.dll.HWPlugin_Shutdown()


def silence(chip):
    for ch in range(8):
        o = score.CH_OFS[ch]
        for r, v in ((0x40 + o, 0x0F), (0x42 + o, 0x0F), (0x12 + o, 0x01), (0x22 + o, 0x7F)):
            chip.write(r, v)
    # 立ち上がりで鳴るので、先に音量を絞る。リセットの直後は、0x84 に 0x0F を書いただけで 4 つとも鳴る
    for ch in range(4):
        chip.write(0x80 + ch, 0x0F)
    chip.write(0x84, 0x0F)


def cmd_one(a):
    """1 本鳴らして録る。装置は開いたプロセスが終わるまで放されないので、1 本ずつ別のプロセスで呼ばれる"""
    ev, segs, end = score.PARTS[a.part[0]]()
    mm, k32 = ctypes.windll.winmm, ctypes.windll.kernel32
    k32.GetCurrentProcess.restype = ctypes.c_void_p
    k32.SetPriorityClass.argtypes = [ctypes.c_void_p, ctypes.c_uint]
    out = Path(a.dir) / f'{a.part[0]}_{a.take}'
    late = []
    with tempfile.TemporaryDirectory() as tmp:
        chip = Chip(Path(a.plugin_dir), a.port, a.slot)
        try:
            rec = subprocess.Popen(['powershell', '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', a.recorder,
                                    '-Device', a.device, '-OutDir', tmp, '-RecordOnly', str(math.ceil(end + 2))],
                                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT, creationflags=subprocess.CREATE_NO_WINDOW)
            said = b''
            for line in rec.stdout:     # この行を出した直後に録り始める
                said += line
                if b'capture device ' in line:
                    break
            else:
                sys.exit('録音が始まらない：' + said.decode('mbcs', 'replace'))
            k32.SetPriorityClass(k32.GetCurrentProcess(), 0x80)
            mm.timeBeginPeriod(1)
            t0 = time.perf_counter() + 1.0
            try:
                for t, r, v in ev:
                    while (d := t0 + t - time.perf_counter()) > 0:
                        if d > 0.003:
                            time.sleep(d - 0.002)
                    chip.write(r, v)
                    late.append((t, time.perf_counter() - (t0 + t)))
                time.sleep(max(0, t0 + end - time.perf_counter()))
            finally:
                mm.timeEndPeriod(1)
                silence(chip)
            rec.stdout.read()
            if rec.wait() != 0:
                sys.exit('録音に失敗した')
        finally:
            chip.close()
        shutil.move(Path(tmp) / 'tones-mga.wav', out.with_suffix('.wav'))
    out.with_suffix('.json').write_text(json.dumps({'late': late}), encoding='utf-8')
    print(f'{out.name}: 書き込みの遅れ 最大 {1000 * max(d for _, d in late):.1f} ms', flush=True)


def cmd_take(a):
    out, repos = Path(a.dir), Path(a.repos)
    out.mkdir(parents=True, exist_ok=True)
    plugin_dir = Path(a.plugin_dir) if a.plugin_dir else repos / 'FitomHwIF' / 'build' / 'Release'
    recorder = Path(a.recorder) if a.recorder else repos / RECORDER
    for f in (plugin_dir / 'fitom_hw.dll', recorder):
        if not f.exists():
            sys.exit(f'{f} が無い')
    for _ in range(a.takes):
        for part in a.part or score.PARTS:
            n = 1
            while (out / f'{part}_{n}.wav').exists():
                n += 1
            r = subprocess.run([sys.executable, __file__, str(out), '--one', '--take', str(n), '--part', part, '--port', a.port,
                                '--device', a.device, '--slot', str(a.slot), '--plugin-dir', str(plugin_dir),
                                '--recorder', str(recorder)]).returncode
            if r != 0:
                sys.exit(f'{part} が録れない（{r}）')


def main():
    sys.stdout.reconfigure(encoding='utf-8')
    sys.stderr.reconfigure(encoding='utf-8')
    ap = argparse.ArgumentParser()
    ap.add_argument('dir')
    ap.add_argument('--port', required=True)
    ap.add_argument('--device', required=True)
    ap.add_argument('--slot', type=int, default=0)
    ap.add_argument('--part', nargs='+', choices=list(score.PARTS))
    ap.add_argument('--takes', type=int, default=1)
    ap.add_argument('--repos', default=str(HERE.parents[2]))
    ap.add_argument('--plugin-dir')
    ap.add_argument('--recorder')
    ap.add_argument('--one', action='store_true', help=argparse.SUPPRESS)
    ap.add_argument('--take', type=int, help=argparse.SUPPRESS)
    a = ap.parse_args()
    (cmd_one if a.one else cmd_take)(a)


if __name__ == '__main__':
    main()
