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
    ('M の $1x の bit7 を、M のキーにする', '\t\t\tif (addr < 0x20 && op == 1)\n',
     '\t\t\tif (addr < 0x20 && op == 0 && data & 0x80)\n\t\t\t\tch_[ch].op[0].state = Eg::Attack;\n\t\t\tif (addr < 0x20 && op == 1)\n'),
    ('$5x の書き込みが、$6x を待つ', '\t\t\t\tUpdatePitch(ch);\n\t\t\t}\n', '\t\t\t\tif (addr >= 0x60)\n\t\t\t\t\tUpdatePitch(ch);\n\t\t\t}\n'),
    ('$6x の書き込みが、$5x を待つ', '\t\t\t\tUpdatePitch(ch);\n\t\t\t}\n', '\t\t\t\tif (addr < 0x60)\n\t\t\t\t\tUpdatePitch(ch);\n\t\t\t}\n'),
    ('ビブラートを倍の速さに', 'vibrato_ >> 10 & 7', 'vibrato_ >> 9 & 7'),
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
    ('リズムの始まりの標本を引かない', 'return level(v - begin) *', 'return level(v) *'),
    ('リズムの位置を終わりで回さない', '(kRhythmBegin[number] + count) % kRhythmLength', '(kRhythmBegin[number] + count)'),
    ('リズムの終わりを一致ではなく大小で決める', '(kRhythmBegin[number] + count - kRhythmEnd[number]) % Core::kRhythmLength == 0', 'kRhythmBegin[number] + count >= kRhythmEnd[number]'),
    ('リズムの遅い方で平均を出さない', 'slow && r.phase < 3 ? (r.last + r.value) >> 1 : r.value', 'r.value'),
    ('リズムの奇数の段を等比に', 'x * 3 >> 2', 'x * 181 >> 8'),
    ('リズムを FM と同じ大きさに', 'kRhythmGain = 302;', 'kRhythmGain = 256;'),
    ('リズムのキーオフで即座に止める', '++r.decay >= kRhythmDecayMax', '++r.decay >= 0'),
    ('リズムのキーオフを 8 段に', '++r.decay >= kRhythmDecayMax', '++r.decay > kRhythmDecayMax'),
    ('リズムのキーオフの間隔を倍に', 'kRhythmRelease = 96;', 'kRhythmRelease = 192;'),
    ('リズムのキーオフの刻みを標本の数で', 'counter_ % kRhythmRelease == 0', 'r.phase == 0 && r.count % 32 == 0'),
    ('リズムのキーオフを、それまでの段を忘れて数える', '++r.decay >= kRhythmDecayMax)', '++r.decay >= kRhythmDecayMax + r.count / kRhythmDecay[number])'),
    ('リズムのキーオフを、音量を含めて数える', '++r.decay >= kRhythmDecayMax', '++r.decay + (ctl & 15) >= kRhythmDecayMax'),
    ('リズムの段を頭打ちにしない', ' && r.decay < kRhythmDecayMax && ', ' && '),
    ('リズムの段の頭打ちを 6 に', ' && r.decay < kRhythmDecayMax && ', ' && r.decay < 6 && '),
    ('$01 の bit0 を見ない', 'if (!(regs_[0x01] & 1))', 'if (false)'),
    ('リズムの番号を替えたら頭から', 'r.number = number;\n', 'r.number = number; r.count = 0; r.decay = 0;\n'),
    ('鳴り終わったら番号を替えても鳴らさない', 'r.playing |= r.key && !AtRhythmEnd(number, r.count);', ''),
    ('終わりが同じ番号に替えても鳴らす', 'r.key && !AtRhythmEnd(number, r.count)', 'r.key'),
    ('番号を替えたときに段を進めない', '\t\t\tStepRhythmDecay(r);\n', '\t\t\tr.tap = (r.count & kRhythmDecay[number] / 2) != 0;\n'),
    ('番号を替えても標本を進めない', '\t\t\tif (r.playing && !(regs_[0x00] & kTestRhythm))\n\t\t\t\tr.count++;\n', ''),
    ('鳴り終わった後の番号替えでも標本を進める', '\t\t\tif (r.playing && !(regs_[0x00] & kTestRhythm))\n\t\t\t\tr.count++;\n', '\t\t\tr.count++;\n'),
    ('DAC の歪みをいつも掛ける', 'if (dacCurve_)\n\t\t\treturn Dac(kFmDac', 'if (true)\n\t\t\treturn Dac(kFmDac'),
    ('DAC の歪みの正負を逆に', 'table.node[v < 0]', 'table.node[v >= 0]'),
    ('DAC の範囲を替えない', 'table.node[v < 0][range]', 'table.node[v < 0][3]'),
    ('DAC の範囲を 1 つずらす', 'table.node[v < 0][range]', 'table.node[v < 0][std::max(range - 1, 0)]'),
    ('DAC の表の 1 点を 1 割大きく', '4132, 4884, 6021', '4132, 5372, 6021'),
    ('DAC の範囲を、いちばん下より下でも替える', 'if (range <= 0)', 'if (false)'),
    ('FM の DAC の、いちばん下の切れ目を無くす', '{ 1117, 1206, 1302, 1410, 1534, 1688, 1877, 2096, 2341 }', '{ 1117, 1240, 1380, 1525, 1680, 1840, 2000, 2170, 2341 }'),
    ('リズムのいちばん上の範囲を、下の範囲と同じ形に', 'table.node[v < 0][range]', 'table.node[v < 0][table.first == 512 ? std::min(range, 3) : range]'),
    ('DAC の表の端で止めずに、小さい値に戻す', 'v = std::clamp(v, -(table.first << 4), (table.first << 4) - 1);', 'v = v < -(table.first << 4) || v >= (table.first << 4) ? v / 2 : v;'),
    ('リズムに FM の曲線を掛ける', 'Dac(kRhythmDac, level(v), oneSide) - Dac(kRhythmDac, level(begin), oneSide)', 'Dac(kFmDac, level(v), oneSide) - Dac(kFmDac, level(begin), oneSide)'),
    ('リズムの DAC の歪みを、音量の前に掛ける', 'Dac(kRhythmDac, level(v), oneSide) - Dac(kRhythmDac, level(begin), oneSide)', 'level(Dac(kRhythmDac, v, oneSide)) - level(Dac(kRhythmDac, begin, oneSide))'),
    ('DAC の歪みを足した後に掛ける', '\t\t\tout = FmDac(out, side != 0x60);\n\t\t\tif (side & 0x20)\n\t\t\t\tleft += out;\n',
     '\t\t\tif (side & 0x20)\n\t\t\t\tleft += out;\n\t\t\tif (ch == kChannels - 1)\n\t\t\t\tleft = FmDac(left, side != 0x60);\n'),
    ('リズムの DAC の歪みを、始まりを引いた後に掛ける', 'Dac(kRhythmDac, level(v), oneSide) - Dac(kRhythmDac, level(begin), oneSide)', 'Dac(kRhythmDac, level(v - begin), oneSide)'),
    ('リズムに DAC の歪みを掛けない', 'if (dacCurve_)\n\t\t\treturn Dac(kRhythmDac', 'if (false)\n\t\t\treturn Dac(kRhythmDac'),
    ('片側だけの音を、両側と同じ大きさに', 'FmDac(out, side != 0x60)', 'FmDac(out, false)'),
    ('歪みを掛けたときの片側の倍率を、一定に', 'y *= between(kOneSideDac[v < 0][range]) / 256;', 'y *= 346.0f / 256;'),
    ('片側の倍率の正負を逆に', 'kOneSideDac[v < 0]', 'kOneSideDac[v >= 0]'),
    ('$01 の bit4 を見ない', '(regs_[0x01] >> 2 & 12)', '(regs_[0x01] >> 2 & 8 | 4)'),
    ('$01 の bit5 を見ない', '(regs_[0x01] >> 2 & 12)', '(regs_[0x01] >> 2 & 4)'),
    ('$01 の bit1 と bit2 を入れ替える', '(regs_[0x01] >> 1 & 3)', '(regs_[0x01] >> 2 & 1 | (regs_[0x01] & 2))'),
    ('$01 の bit4 が 0 のときの大きさを、1 のときと同じに', '(oneSide ? kRhythmOneSide : 256)', '256'),
    ('$78 からの写しを外す', 'addr = Address(addr);', 'addr &= 0xff;'),
    ('$00 の bit0 を見ない', 'regs_[0x00] & kTestLoud ? 0 : ', ''),
    ('$00 の bit0 で TL だけを 0 に', 'regs_[0x00] & kTestLoud ? 0 : o.level + o.tl', 'o.level + (regs_[0x00] & kTestLoud ? 0 : o.tl)'),
    ('$00 の bit1 で、エンベロープを全部止める', 'return shift == 1 && !(counter & 1);', 'return 0;'),
    ('$00 の bit1 で、速いエンベロープも止める', '\t\t\tint shift = 12 - (rate >> 2);\n', '\t\t\tint shift = 12 - (rate >> 2);\n\t\t\tif (carry && shift <= 0)\n\t\t\t\treturn 0;\n'),
    ('$00 の bit1 を、エンベロープが見ない', 'if (carry)\n', 'if (false)\n'),
    ('$00 の bit1 で、ビブラートの位置を止める', '(vibrato_ & ~1023u) + 1024 + ', '(vibrato_ & ~1023u) + '),
    ('$00 の bit1 で、ビブラートの段の中の位置も止める', ' + ((vibrato_ + 1) & 1023)', ' + (vibrato_ & 1023)'),
    ('$00 の bit2 を見ない', 'o.phase = test & kTestPhase ? 0 : ', 'o.phase = '),
    ('$00 の bit2 の間、位相を止めるだけで 0 に戻さない', 'o.phase = test & kTestPhase ? 0 : ', 'o.phase = test & kTestPhase ? o.phase : '),
    ('$00 の bit3 の直流を出さない', 'left = right = test & kTestDac ? kFoldOffset : 0;', 'left = right = 0;'),
    ('$00 の bit3 を、FM が見ない', 'if (regs_[0x00] & kTestDac)\n\t\t\treturn Dac(kFoldDac, v, oneSide);', ''),
    ('$00 の bit3 のリズムを、FM と同じ細かさで', 'level(v) >> 1, oneSide', 'level(v), oneSide'),
    ('$00 の bit3 のリズムを、FM と同じ大きさで', ' * kFoldRhythm[v < 0] / 256', ''),
    ('$00 の bit4 を見ない', 'if (test & kTestVibrato)', 'if (false)'),
    ('$00 の bit4 で、ビブラートのカウンタを止めるだけ', 'if (test & kTestVibrato)\n\t\t\tvibrato_ = 0;', 'if (test & kTestVibrato)\n\t\t\tvibrato_ += 0;'),
    ('$00 の bit4 で、ビブラートの位置だけを戻す', 'if (test & kTestVibrato)\n\t\t\tvibrato_ = 0;', 'if (test & kTestVibrato)\n\t\t\tvibrato_ = (vibrato_ + 1) & 1023;'),
    ('$00 の bit5 で、鳴っている音の段を止めない', 'r.decay < kRhythmDecayMax && !(regs_[0x00] & kTestRhythm))', 'r.decay < kRhythmDecayMax)'),
    ('$00 の bit5 で、キーオフの段を止めない', 'kRhythmRelease == 0 && !(regs_[0x00] & kTestRhythm)', 'kRhythmRelease == 0'),
    ('$00 の bit5 を、番号替えが見ない', 'if (r.playing && !(regs_[0x00] & kTestRhythm))', 'if (r.playing)'),
    ('$00 の bit5 で、位置を飛ばさない', 'regs_[0x00] & kTestRhythm ? kTestStuck : 0', '0'),
    ('$00 の bit5 で、鳴っている音の位置も飛ばす', 'r.stuck &= (regs_[0x00] & kTestRhythm) != 0;', 'r.stuck = (regs_[0x00] & kTestRhythm) != 0;'),
    ('$00 の bit5 で、桁上がりの直後も固定したままに', '\t\tr.count++;\n\t\tStepRhythmDecay(r);\n\t\t// 固定', '\t\tr.count++;\n\t\tif (r.stuck)\n\t\t\tr.count |= kTestStuck;\n\t\tStepRhythmDecay(r);\n\t\t// 固定'),
    ('$00 の bit5 で、番号の終わりに止める', '(!r.stuck || r.count == kRhythmLength)', 'true'),
    ('$00 の bit5 で、番号 6 も止めない', '(!r.stuck || r.count == kRhythmLength)', '!r.stuck'),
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
