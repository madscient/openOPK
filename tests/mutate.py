"""chip_test の判別力を見る。src/opk_core.cpp を 1 か所ずつ壊して組み、試験が落ちるかを出す。

    py tests/mutate.py [名前に含む語 ...]          （リポジトリの根で。語を付けると、当たった改変だけを試す）

壊すのは build/mutate/ に作る写しで、元のファイルには触らない。1 つでも通ってしまえば、終了コードは 1。
"""
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
WORK = ROOT / 'build' / 'mutate'
JOBS = 4
MUTATIONS = [
    ('負の側を 2 の補数に', 'return p & 512 ? ~v : v;', 'return p & 512 ? -v : v;'),
    ('FB の和を片方ずつシフト', '(c.feedback[0] + c.feedback[1]) >> (9 - fb)', '(c.feedback[0] >> (9 - fb)) + (c.feedback[1] >> (9 - fb))'),
    ('変調を今の標本に', 'int out = Output(c.op[1], c.feedback[0]);', 'int out = Output(c.op[1], Output(c.op[0], self));'),
    ('SL 15 を 45dB に', '(o.sl == 15 ? 31 : o.sl)', '(o.sl == 15 ? 15 : o.sl)'),
    ('キャリアの TL を 7 ビットに', 'r[0x10] == 0xff ? kEgMax : r[0x10];', 'r[0x10] == 0xff ? kEgMax : op ? r[0x10] & 0x7f : r[0x10];'),
    ('KSR を無視', 'ctl & 0x10 ? ks : ks >> 2', 'ks >> 2'),
    ('KSR の弱い側を 0 に', 'ctl & 0x10 ? ks : ks >> 2', 'ctl & 0x10 ? ks : 0'),
    ('EG を 1 段速く', 'int shift = 12 - (rate >> 2);', 'int shift = 11 - (rate >> 2);'),
    ('連動を外す', 'if (regs_[0x70 + ch] & 0x80)', 'if (false)'),
    ('ビブラートを倍の速さに', 'counter_ >> 10 & 7', 'counter_ >> 9 & 7'),
    ('ビブラートを半分の深さに', '(f >> 7) >> (pos & 1)', '(f >> 8) >> (pos & 1)'),
    ('ビブラートの段の大小を逆に', '(f >> 7) >> (pos & 1)', '(f >> 7) >> (~pos & 1)'),
    ('BLK 0・MUL 0 の端数を切り上げる', '* o.multiple) >> 1', '* o.multiple + 1) >> 1'),
    ('打ち直しの前に絞らない', 'key ? Eg::Damp', 'key ? Eg::Attack'),
    ('絞る速さを半分に', 'case Eg::Damp:    r = 12;', 'case Eg::Damp:    r = 11;'),
    ('打ち直しで位相を戻さない', '\to.phase = 0;', '\to.phase += 0;'),
    ('打ち直しでモジュレータを先に始める', 'if (c.op[1].state == Eg::Damp && c.op[1].level >= kEgMax)\n\t\t\t\tfor (Operator& o : c.op)\n',
     'for (Operator& o : c.op)\n\t\t\t\tif (o.state == Eg::Damp && o.level >= kEgMax)\n'),
    ('AR 0 を規則の外に置かない', 'const int rate = r ? std::min(63, r * 4 + o.rks) : 0;', 'const int rate = std::min(63, r * 4 + 4 + o.rks);'),
    ('同じ KON の書き込みで打ち直す', 'if (key != ch_[ch].key)', 'if (key || key != ch_[ch].key)'),
    ('0xFF を刻みどおりに', 'r[0x10] == 0xff ? kEgMax : r[0x10];', 'r[0x10];'),
    ('MUL 13 を 13 倍に', '20, 20, 24, 24, 30, 30', '20, 20, 24, 26, 30, 30'),
    ('リズムの番号 4 を 1 標本ずらす', '11240, 14088, 0, 0, 0', '11240, 14089, 0, 0, 0'),
    ('リズムの番号 6 を途中で止める', '16384, 8192, 16384, 16384 };', '16384, 8192, 16000, 16384 };'),
    ('リズムの番号 5 の段を倍の間隔に', '512, 512, 1024, 16384', '512, 512, 2048, 16384'),
    ('リズムの始まりの標本を引かない', ': level(v - begin) *', ': level(v) *'),
    ('リズムの位置を終わりで回さない', '(kRhythmBegin[number] + count) % kRhythmLength', '(kRhythmBegin[number] + count)'),
    ('リズムの終わりを一致ではなく大小で決める', '(kRhythmBegin[number] + count - kRhythmEnd[number]) % Core::kRhythmLength == 0', 'kRhythmBegin[number] + count >= kRhythmEnd[number]'),
    ('リズムの遅い方で平均を出さない', 'slow && r.phase < 3 ? (r.last + r.value) >> 1 : r.value', 'r.value'),
    ('リズムの奇数の段を等比に', 'x * 3 >> 2', 'x * 181 >> 8'),
    ('リズムを FM と同じ大きさに', 'kRhythmGain = 302;', 'kRhythmGain = 256;'),
    ('リズムのキーオフで即座に止める', '++r.decay >= kRhythmDecayMax', '++r.decay >= 0'),
    ('リズムのキーオフを 8 段に', '++r.decay >= kRhythmDecayMax', '++r.decay > kRhythmDecayMax'),
    ('リズムのキーオフの間隔を倍に', 'kRhythmRelease = 96;', 'kRhythmRelease = 192;'),
    ('リズムのキーオフの刻みを標本の数で', 'counter_ % kRhythmRelease == 0', 'r.phase == 0 && r.count % 32 == 0'),
    ('リズムのキーオフを、それまでの段を忘れて数える', 'counter_ % kRhythmRelease == 0 && ++r.decay >= kRhythmDecayMax',
     'counter_ % kRhythmRelease == 0 && ++r.decay >= kRhythmDecayMax + r.count / kRhythmDecay[number]'),
    ('リズムのキーオフを、音量を含めて数える', '++r.decay >= kRhythmDecayMax', '++r.decay + (ctl & 15) >= kRhythmDecayMax'),
    ('リズムの段を頭打ちにしない', ' && r.decay < kRhythmDecayMax)', ')'),
    ('リズムの段の頭打ちを 6 に', ' && r.decay < kRhythmDecayMax)', ' && r.decay < 6)'),
    ('$01 の bit0 を見ない', 'if (!(regs_[0x01] & 1))', 'if (false)'),
    ('リズムの番号を替えたら頭から', 'r.number = number;\n', 'r.number = number; r.count = 0; r.decay = 0;\n'),
    ('鳴り終わったら番号を替えても鳴らさない', 'r.playing |= r.key && !AtRhythmEnd(number, r.count);', ''),
    ('終わりが同じ番号に替えても鳴らす', 'r.key && !AtRhythmEnd(number, r.count)', 'r.key'),
    ('番号を替えたときに段を進めない', '\t\t\tStepRhythmDecay(r);\n', '\t\t\tr.tap = (r.count & kRhythmDecay[number] / 2) != 0;\n'),
    ('番号を替えても標本を進めない', '\t\t\tif (r.playing)\n\t\t\t\tr.count++;\n', ''),
    ('鳴り終わった後の番号替えでも標本を進める', '\t\t\tif (r.playing)\n\t\t\t\tr.count++;\n', '\t\t\tr.count++;\n'),
    ('DAC の歪みをいつも掛ける', 'if (dacCurve_)', 'if (true)'),
    ('DAC の歪みの正負を逆に', 'table[v < 0]', 'table[v >= 0]'),
    ('DAC の範囲を替えない', '[range - 9]', '[3]'),
    ('DAC の範囲を 1 つずらす', '[range - 9]', '[std::max(range - 10, 0)]'),
    ('DAC の表の 1 点を 1 割大きく', '4132, 4884, 6021', '4132, 5372, 6021'),
    ('DAC の範囲を 512 より下でも替える', 'range == 9 ? a / 64 : (m - 0.5f) * 16', '(m - 0.5f) * 16'),
    ('リズムの 4096 より上を、下の範囲と同じ形に', '[range - 9]', '[std::min(range - 9, 3)]'),
    ('DAC の表の端で止めずに、小さい値に戻す', 'v = std::clamp(v, -(512 << (N - 1)), (512 << (N - 1)) - 1);', 'v = v < -(512 << (N - 1)) || v >= (512 << (N - 1)) ? v / 2 : v;'),
    ('リズムに FM の曲線を掛ける', 'Dac(kRhythmDac, level(v)) - Dac(kRhythmDac, level(begin))', 'Dac(kFmDac, level(v)) - Dac(kFmDac, level(begin))'),
    ('リズムの DAC の歪みを、音量の前に掛ける', 'Dac(kRhythmDac, level(v)) - Dac(kRhythmDac, level(begin))', 'level(Dac(kRhythmDac, v)) - level(Dac(kRhythmDac, begin))'),
    ('DAC の歪みを足した後に掛ける', '\t\t\tif (dacCurve_)\n\t\t\t\tout = Dac(kFmDac, out);\n\t\t\tif (ctl & 0x20)\n\t\t\t\tleft += out;\n',
     '\t\t\tif (ctl & 0x20)\n\t\t\t\tleft += out;\n\t\t\tif (dacCurve_ && ch == kChannels - 1)\n\t\t\t\tleft = Dac(kFmDac, left);\n'),
    ('リズムの DAC の歪みを、始まりを引いた後に掛ける', 'Dac(kRhythmDac, level(v)) - Dac(kRhythmDac, level(begin))', 'Dac(kRhythmDac, level(v - begin))'),
    ('リズムに DAC の歪みを掛けない', 'dacCurve_ ? Dac(kRhythmDac, level(v)) - Dac(kRhythmDac, level(begin)) : ', ''),
]


def worker(job):
    """割り当てられた分を、自分の写しの中で順に壊して試す"""
    index, items = job
    top = WORK / str(index)
    exe = top / 'build' / 'Release' / 'chip_test.exe'
    shutil.rmtree(top, ignore_errors=True)
    for d in ('src', 'tests'):
        shutil.copytree(ROOT / d, top / d, ignore=shutil.ignore_patterns('__pycache__'))
    shutil.copy(ROOT / 'CMakeLists.txt', top)
    subprocess.run(['cmake', '-S', str(top), '-B', str(top / 'build'), '-DOPENOPK_BUILD_TOOLS=OFF', '-DCMAKE_BUILD_TYPE=Release'],
                   capture_output=True, check=True)
    src = top / 'src' / 'opk_core.cpp'
    text = (ROOT / 'src' / 'opk_core.cpp').read_bytes().decode('utf-8').replace('\r\n', '\n')
    result = []
    for name, a, b in items:
        if text.count(a) != 1:
            result.append((name, f'置き換える所が {text.count(a)} か所ある'))
            continue
        src.write_bytes(text.replace(a, b).encode('utf-8'))
        r = subprocess.run(['cmake', '--build', str(top / 'build'), '--config', 'Release', '--target', 'chip_test'], capture_output=True)
        if r.returncode:
            result.append((name, '組めない'))
            continue
        r = subprocess.run([str(exe if exe.exists() else top / 'build' / 'chip_test')], capture_output=True)
        lines = [s for s in r.stderr.decode('utf-8', 'replace').splitlines() if s.startswith('NG')]
        result.append((name, f'落ちた（{len(lines)} 件。{lines[0][4:]}）' if r.returncode and lines else
                       f'異常終了（{r.returncode}）' if r.returncode else '通ってしまった'))
    return result


def main():
    sys.stdout.reconfigure(encoding='utf-8')
    chosen = [m for m in MUTATIONS if not sys.argv[1:] or any(s in m[0] for s in sys.argv[1:])]
    if not chosen:
        sys.exit('当たる改変が無い')
    items = [('壊さない', 'namespace openopk', 'namespace openopk')] + chosen
    bad = 0
    with ThreadPoolExecutor(JOBS) as ex:
        for result in ex.map(worker, [(i, items[i::JOBS]) for i in range(JOBS)]):
            for name, what in result:
                print(f'{name}: {what}')
                bad += what != '通ってしまった' if name == '壊さない' else not what.startswith('落ちた')
    print(f'{len(chosen)} 通りのうち、期待と違うもの {bad}')
    return bad != 0


if __name__ == '__main__':
    sys.exit(main())
