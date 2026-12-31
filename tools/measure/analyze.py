"""score.py の譜面を鳴らした WAV から、区間ごとの測定値を出す。

    py analyze.py PART WAV [--clock 3579545]

WAV は take.py の録音か、opkrender の描画。録音の頭のずれは、譜面の鳴る区間と音の大きさの並びを合わせて求める。
"""
import argparse
import sys
import wave
from pathlib import Path

import numpy as np

import score


def read(path):
    with wave.open(str(path), 'rb') as w:
        assert w.getsampwidth() == 2 and w.getnchannels() == 2, '16bit ステレオだけを読む'
        x = np.frombuffer(w.readframes(w.getnframes()), '<i2').reshape(-1, 2).astype(float) / 32768
        return x, w.getframerate()


# take.py は録音を始めて 1 秒後に鳴らす。録音の口が動き出す時刻を足した実績は 0.84〜0.94 秒で、まれに 0.36 秒まで早まる。
# 目印の音を置いた譜面（score.MARKED）は広く探す。ほかは、譜面の音の間隔（0.4 秒以上）より狭くする
TAKE_OFFSET = range(780, 1060)
TAKE_OFFSET_MARKED = range(200, 1060)


def db(v):
    return 20 * np.log10(np.maximum(v, 1e-9))


class Take:
    def __init__(self, part, path):
        self.part = part
        self.ev, self.segs, self.end = score.PARTS[part]()
        self.st, self.fs = read(path)
        self.st = self.st - self.st.mean(axis=0)
        self.x = self.st.mean(axis=1)
        self.ofs = self.align((TAKE_OFFSET_MARKED if part in score.MARKED else TAKE_OFFSET) if Path(path).with_suffix('.json').exists() else range(0, 1500))
        n0 = int((self.ofs + 0.1) * self.fs)
        self.noise = np.sqrt(np.mean(self.x[max(0, n0):n0 + int(0.4 * self.fs)] ** 2))
        self.clip = int(np.sum(np.abs(self.st) >= 32767 / 32768))

    def align(self, reach):
        """キーオンしている時間の並びと音の大きさ、キーオンの瞬間と音の立ち上がりを、両方合わせる。
        減衰の速い音は前者だけでは決まらず、立ち上がりの遅い音は後者だけでは決まらない。
        探す範囲が狭いときは後者だけで合わせる。大きい音と小さい音が交互に並ぶ譜面では、前者が 1 区間ずれた所を選ぶ"""
        h = self.fs // 1000
        n = len(self.x) // h
        e = np.sqrt(np.mean(self.x[:n * h].reshape(n, h) ** 2, axis=1))
        e = np.maximum(db(e), np.percentile(db(e), 95) - 40)
        rise = np.maximum(np.concatenate((e[3:] - e[:-3], np.zeros(3))), 0)
        e, rise = (e - e.mean()) / e.std(), (rise - rise.mean()) / rise.std()
        gate, edge, on = np.zeros(int(self.end * 1000)), np.zeros(int(self.end * 1000)), {}
        trigger, volume, off = 0, [0] * 4, {}
        for t, r, v in self.ev:
            if r & 0xF2 == 0x12:
                if v & 0x80:
                    if r not in on:
                        on[r] = t
                        if t - off.get(r, -1) > 0.02:       # 離した直後のキーオンは、消えるまで絞ってから鳴るので、立ち上がりがずれる
                            edge[int(t * 1000) - 2:int(t * 1000) + 3] = 1
                elif r in on:
                    gate[int(on.pop(r) * 1000):int(t * 1000)] = 1
                    off[r] = t
            elif 0x80 <= r < 0x84:
                volume[r - 0x80] = v & 15
            elif r == 0x84:
                if any(v & ~trigger & 1 << c and volume[c] < 15 for c in range(4)):
                    gate[int(t * 1000):int(t * 1000) + 150] = 1
                    edge[int(t * 1000) - 2:int(t * 1000) + 3] = 1
                trigger = v
        gate, edge = (gate - gate.mean()) / gate.std(), (edge - edge.mean()) / edge.std()
        best = max((k for k in reach if k < max(1, n - len(gate) + 1500)),
                   key=lambda k: float((np.dot(e[k:k + len(gate)], gate[:len(e) - k]) if len(reach) > 1000 else 0) + np.dot(rise[k:k + len(edge)], edge[:len(e) - k])))
        return best / 1000

    def cut(self, s, head=0.03, tail=0.01, ch=None):
        a, b = (int((self.ofs + t) * self.fs) for t in (s['t0'] + head, s['t1'] - tail))
        return (self.x if ch is None else self.st[:, ch])[a:b]


def freq(x, fs, near=None):
    """正弦波の周波数。FFT の山から始め、前半と後半の位相の進みで詰める"""
    w = np.hanning(len(x))
    n = 1 << int(np.ceil(np.log2(len(x) * 4)))
    sp = np.abs(np.fft.rfft(x * w, n))
    lo = max(1, int(8 * n / fs))
    if near:
        lo, hi = int(near * 0.9 * n / fs), int(near * 1.1 * n / fs) + 2
        f = (lo + int(np.argmax(sp[lo:hi]))) * fs / n
    else:
        f = (lo + int(np.argmax(sp[lo:]))) * fs / n
    h = len(x) // 2
    wh = np.hanning(h)
    t = np.arange(len(x)) / fs
    for _ in range(4):
        z = x * np.exp(-2j * np.pi * f * t)
        a, b = np.sum(z[:h] * wh), np.sum(z[h:2 * h] * wh)
        f += np.angle(b / a) / (2 * np.pi * h / fs)
    return f


def amp(x, fs, f):
    w = np.hanning(len(x))
    return 2 * abs(np.sum(x * w * np.exp(-2j * np.pi * f * np.arange(len(x)) / fs))) / np.sum(w)


def envelope(x, fs, f, win=0.004):
    """周波数 f の成分の大きさの時間変化。窓は f の周期の整数倍"""
    n = max(1, int(round(win * f))) * fs / f
    n = int(round(n))
    z = x * np.exp(-2j * np.pi * f * np.arange(len(x)) / fs)
    c = np.cumsum(np.concatenate(([0], z)))
    return np.arange(len(z) - n + 1) / fs + n / 2 / fs, 2 * np.abs(c[n:] - c[:-n]) / n


def slope(t, e, floor, top=-3.0, bottom=-33.0):
    """最大から top dB 下がった所と、初めて bottom dB 下がった所の間の傾き (dB/秒)"""
    d = db(e)
    p = int(np.argmax(d))
    d, t = d[p:] - d[p], t[p:]
    limit = max(bottom, db(floor) + 12 - db(e[p]))
    a = int(np.argmax(d < top)) if np.any(d < top) else 0
    b = int(np.argmax(d < limit)) if np.any(d < limit) else len(d)
    if b - a < 8:
        return np.nan, np.nan
    k = np.polyfit(t[a:b], d[a:b], 1)
    return k[0], float(np.std(d[a:b] - np.polyval(k, t[a:b])))


def peaks(x, fs, n=30, rel=-62):
    w = np.blackman(len(x))
    m = 1 << int(np.ceil(np.log2(len(x) * 4)))
    sp = 2 * np.abs(np.fft.rfft(x * w, m)) / np.sum(w)
    d = db(sp)
    top = d.max()
    out = []
    span = int(12 * m / len(x))
    for i in np.argsort(d)[::-1]:
        if d[i] < top + rel or len(out) >= n:
            break
        if all(abs(i - j) > span for j, _, _ in out):
            out.append((int(i), i * fs / m, d[i]))
    return [(f, v) for _, f, v in out]


def show_pitch(k, a):
    print('区間          blk  fn low mul       Hz        Hz/(fn*2^blk*mul)')
    base = None
    for s in k.segs:
        x = k.cut(s)
        if np.sqrt(np.mean(x ** 2)) < 4 * k.noise:
            print(f'{s["name"]:12s} 鳴らない')
            continue
        f = freq(x, k.fs)
        m = s['mul'] or 0.5
        r = f / (s['fn'] * 2 ** s['blk'] * m)
        base = base or r
        print(f'{s["name"]:12s} {s["blk"]:3d} {s["fn"]:4d} {s["low"]:2d} {s["mul"]:3d} {f:12.4f}  {r:.7f}  ({1200 * np.log2(r / base):+8.2f} cent)')
    print('K の候補:', '  '.join(f'fs=クロック/{d}: 2^{np.log2(a.clock / d / base):.4f}' for d in (64, 72, 80, 96, 108, 112, 128, 144)))


def show_level(k, a):
    ref = {}
    for s in k.segs:
        x = k.cut(s, 0.06)
        if s['name'].startswith('vol'):
            f = freq(x, k.fs)
            v = db(amp(x, k.fs, f))
            ref.setdefault('vol', v)
            step = (ref['vol'] - v) / s['vol'] if s['vol'] else 0
            print(f'{s["name"]:8s} {v:7.2f} dBFS  {v - ref["vol"]:7.2f} dB  1 目盛 {step:.4f} dB')
        else:
            f0 = ref.setdefault('f0', freq(x, k.fs))
            a0, side = amp(x, k.fs, f0), [amp(x, k.fs, f0 * h) for h in (2, 4, 5, 7)]
            print(f'{s["name"]:8s} 基音 {db(a0):7.2f}  ' + ' '.join(f'{db(v) - ref["vol"]:7.2f}' for v in side) +
                  f'   変調指数(小さいときの近似) {index(a0, side):.5f}')


def index(a0, side):
    """基音 f0、変調 3f0。2f0 と 4f0 はどちらも J1(b)。比 J1/J0 から b を解く"""
    r = (side[0] + side[1]) / 2 / a0
    b = np.linspace(0, 2.3, 4601)
    t = np.linspace(0, np.pi, 721)
    q = _bessel(1, b, t) / np.maximum(_bessel(0, b, t), 1e-9)
    return float(np.interp(r, q, b))


def _bessel(n, b, t):
    return np.trapezoid(np.cos(n * t[None, :] - b[:, None] * np.sin(t)[None, :]), t, axis=1) / np.pi


def show_env(k, a):
    if not a.k:
        sys.exit('--k が要る（pitch の Hz/(fn*2^blk*mul)）')
    for s in k.segs:
        x = k.cut(s, 0.0, 0.0)
        f0 = s['fn'] * 2 ** s['blk'] * (s.get('mul') or 0.5) * a.k
        f = f0
        t, e = envelope(x, k.fs, f, 0.002)
        if s['name'].startswith('sl') or s['name'].startswith('dp'):
            print(f'{s["name"]:12s} 頭 {db(np.max(e)):7.2f}  50ms {db(np.interp(0.05, t, e)):7.2f}  終わり {db(np.median(e[-len(e) // 8:])):7.2f} dBFS')
        elif s['name'].startswith('ar'):
            full = np.median(e[-len(e) // 10:])
            hit = [t[np.argmax(e >= full * 10 ** (-d / 20))] * 1000 if np.any(e >= full * 10 ** (-d / 20)) else np.nan for d in (40, 20, 10, 6, 3, 1)]
            print(f'{s["name"]:12s} 最後の大きさ {db(full):7.2f} dBFS  届くまで(ms) ' + '  '.join(f'-{d}dB {h:8.2f}' for d, h in zip((40, 20, 10, 6, 3, 1), hit)))
        else:
            v, r = slope(t, e, k.noise)
            print(f'{s["name"]:12s} {v:10.3f} dB/秒  (直線からのずれ {r:.2f} dB)  頭 {db(np.max(e)):7.2f} dBFS')


def show_spec(k, a):
    for s in k.segs:
        x = k.cut(s, 0.05)
        print(f'{s["name"]:12s} ' + '  '.join(f'{f:9.2f}:{v:6.1f}' for f, v in sorted(peaks(x, k.fs, 14, -50))))


def show_alias(k, a):
    if not a.k:
        sys.exit('--k が要る（pitch の Hz/(fn*2^blk*mul)）。基音は最大の山とは限らない')
    lines = []
    for s in k.segs:
        x = k.cut(s, 0.05)
        ps = peaks(x, k.fs)
        if s['name'].startswith('alias'):
            f0 = s['car'][1] * 2 ** s['car'][0] * a.k
            odd = [(f, v) for f, v in ps if abs(f / f0 - round(f / f0)) * f0 > 6][:12]
            lines.append((f0, odd))
            print(f'{s["name"]:12s} f0={f0:.2f}  倍音でない線: ' + '  '.join(f'{f:.1f}:{v:.0f}' for f, v in odd))
        else:
            print(f'{s["name"]:12s} ' + '  '.join(f'{f:.1f}:{v:.0f}' for f, v in ps[:6]))
    cand = np.arange(15000, 62000, 1.0)
    miss, total = np.zeros(len(cand)), 0
    for f0, odd in lines:
        for f, v in odd:
            d = np.min([np.abs((c := (n * cand + q * f) / f0) - np.round(c)) * f0 for n in (1, 2) for q in (1, -1)], axis=0)
            miss += np.minimum(d, 20) / 20
            total += 1
    if not total:
        print('倍音でない線が無い')
        return
    seen = []
    for i in np.argsort(miss):
        if all(abs(cand[i] - c) > 40 for c in seen):
            seen.append(cand[i])
            print(f'標本化周波数の候補 {cand[i]:.0f} Hz（クロック / {a.clock / cand[i]:.3f}）  線のずれの平均 {miss[i] / total * 20:.2f} Hz（20 で頭打ち、{total} 本）')
        if len(seen) == 5:
            break


def show_smoke(k, a):
    for s in k.segs:
        l, r = k.cut(s, ch=0), k.cut(s, ch=1)
        rms = lambda v: db(np.sqrt(2 * np.mean(v ** 2)))
        x = l if rms(l) > rms(r) else r
        print(f'{s["name"]:8s} L {rms(l):7.2f}  R {rms(r):7.2f} dBFS  {freq(x, k.fs):9.3f} Hz')


def show_rhythm(k, a):
    for s in k.segs:
        x = k.cut(s, 0.0, 0.0)
        n = int(0.005 * k.fs)
        e = np.sqrt(np.mean(x[:len(x) // n * n].reshape(-1, n) ** 2, axis=1))
        on = np.flatnonzero(e > max(4 * k.noise, e.max() * 0.02))
        length = (on[-1] - on[0] + 1) * 5 if len(on) else 0
        sp = np.abs(np.fft.rfft(x * np.hanning(len(x)))) ** 2
        fr = np.fft.rfftfreq(len(x), 1 / k.fs)
        print(f'{s["name"]:12s} 最大 {db(np.abs(x).max()):7.2f} dBFS  実効 {db(np.sqrt(np.sum(x ** 2) / k.fs)):7.2f}  長さ {length:5d} ms  重心 {np.sum(fr * sp) / np.sum(sp):7.0f} Hz')


SHOW = {'smoke': show_smoke, 'pitch': show_pitch, 'indep': show_spec, 'alias': show_alias, 'level': show_level, 'env_decay': show_env,
        'env_scale': show_env, 'env_attack': show_env, 'env_release': show_env, 'wave': show_spec, 'rhythm': show_rhythm,
        'tl_edge': show_spec, 'channels': show_spec, 'mix': show_spec, 'rekey': show_env, 'scale_low': show_env, 'bits': show_spec,
        'rhythm_rom': show_rhythm, 'rhythm_gate': show_rhythm}


def main():
    sys.stdout.reconfigure(encoding='utf-8')
    ap = argparse.ArgumentParser()
    ap.add_argument('part', choices=list(SHOW))
    ap.add_argument('wav')
    ap.add_argument('--clock', type=float, default=3579545)
    ap.add_argument('--k', type=float, default=0, help='pitch で求めた Hz/(fn*2^blk*mul)。周波数の探し始めに使う')
    a = ap.parse_args()
    k = Take(a.part, a.wav)
    print(f'== {a.part} {a.wav}  頭のずれ {k.ofs:.3f} 秒  雑音の床 {db(k.noise):.1f} dBFS  最大 {db(np.abs(k.st).max()):.1f} dBFS  飽和 {k.clip}')
    SHOW[a.part](k, a)


if __name__ == '__main__':
    main()
