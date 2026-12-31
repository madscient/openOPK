"""openOPK の描画と実チップの録音を、区間ごとに波形で比べる。

    py match.py PART WAV OPKRENDER [--seg NAME ...] [--ch 0] [--curve] [--dac]

チップの出力段は非線形で、その後ろに標本の保持、交流結合、録音の口の帯域がある。そこで、チップの標本化周波数で描画し、
「描画の値 → 1 本の曲線 → 周波数特性」を録音に当てはめた残りで見る。残りは録音の実効値に対する割合（%）。床は、録音の雑音の
実効値の割合で、残りはこれより小さくならない。
曲線は区間ごとに最小二乗で求める。描画の波形の形か速さが違えば、同じ描画の値に違う録音の値が対応して、残りが大きくなる。
--dac を付けると、曲線は求めず、エンジンの DAC の歪みを掛けた描画に倍率だけを合わせる。重ねた音はこちらで見る。曲線はチャンネルごとに
掛かるので、和に 1 本の曲線を当てはめる形では合わない。
録音の極性は描画と逆なので、返してから合わせる。向きは FM の波形で決めた（正弦波では決まらない）。
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

os.environ.setdefault('OPENBLAS_NUM_THREADS', '1')    # 何本も同時に走らせると、行列の計算が奪い合いになる
import numpy as np

import analyze
import score

CLOCK = 3579545
DIVIDER = 64
RATE = CLOCK // DIVIDER             # 描画はこの整数の周波数で素通しにする。実際との差は 7ppm
LEAD = 0.1          # 区間の前に足す助走（秒）。交流結合の過渡をここから始める。音の間がこれより短い譜面では、前の音が入って残りが大きく出る
REACH = (0.0002, 0.0042)            # 録音全体に共通の遅れを探す範囲（秒）。analyze の頭合わせは 2ms ほど早い側に寄る
JITTER = 0.0011     # 区間ごとに詰める範囲（秒）。書き込みが台に届くまでの揺れは、送った側の記録に残らない
# チップの出力から録音までの低域の特性。1 次の高域通過 2 段 (Hz) と、2 次の 1 段 (Hz, Q)。`pitch` の 13〜680Hz の音で測った
# 振幅と位相に当てはめた値。19Hz は基板の結合コンデンサ（部品の値からは 17Hz）、残りは録音機に当たると見るが、確かめていない
POLES = (19.0, 49.7)
PAIR = (13.6, 0.82)
BAND = 14000.0      # これより上は録音の口の特性で合わないので比べない


def late(wav):
    """take.py が残した、予定の時刻 → 実際の遅れ（秒）。描画も実際の時刻で行わないと、遅れた 1 件で波形がずれる"""
    p = Path(wav).with_suffix('.json')
    return dict(json.loads(p.read_text(encoding='utf-8'))['late']) if p.exists() else {}


def render(part, exe, delay={}, rhythm='-', dac=False):
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
        plan, wav = Path(tmp) / 'p.txt', Path(tmp) / 'p.wav'
        ev, _, end = score.PARTS[part]()
        plan.write_text(''.join(f'{t + delay.get(t, 0):.6f} {r:02x} {v:02x}\n' for t, r, v in ev) + f'{end:.6f} end\n', encoding='ascii')
        subprocess.run([str(Path(exe).resolve()), str(plan), str(wav), str(RATE), str(RATE * DIVIDER), '0', str(rhythm), str(int(dac))], check=True)
        return analyze.read(wav)[0]


def lengths(n, fs):
    """録音 n 標本以下で、描画の標本数がほぼ整数になる長さの組"""
    m = np.arange(n - 400, n + 1) & ~1
    c = m * (CLOCK / DIVIDER) / fs
    i = int(np.argmin(np.abs(c - np.round(c)) + np.array([0.02 * (max(_factor(int(v)), 7) > 13) for v in m])))
    return int(m[i]), int(round(c[i]))


def _factor(n):
    p = 2
    while p * p <= n:
        if n % p:
            p += 1
        else:
            n //= p
    return n


def path(f):
    """チップの出力から録音までの低域の特性（複素）"""
    h = np.ones(len(f), complex)
    for p in POLES:
        h *= (1j * f / p) / (1 + 1j * f / p)
    s = 1j * f / PAIR[0]
    return h * s * s / (s * s + s / PAIR[1] + 1)


def nodes(y, count=24):
    """曲線の節。等間隔に、0 の近くだけ細かく足す"""
    lo, hi = y.min(), y.max()
    fine = max(-lo, hi) * 2.0 ** -np.arange(1, 7)
    q = np.unique(np.concatenate((np.linspace(lo, hi, count), fine[fine < hi], -fine[-fine > lo], [0.0])))
    return q[np.concatenate(([True], np.diff(q) > (hi - lo) * 1e-3))]


class Fit:
    """録音 x に描画 y（チップの標本）を合わせる。残りは start 標本目から後ろで見る。straight なら曲線を当てはめず、倍率だけを合わせる"""

    def __init__(self, x, y, fs, start=240, straight=False):
        self.q, self.fs, self.a, self.n = np.array([y.min(), y.max()]) if straight else nodes(y), fs, start, len(x)
        n, m = 2 * self.n, 2 * len(y)
        f = np.fft.rfftfreq(n, 1 / fs)
        band = np.clip((BAND * 1.05 - f) / (BAND * 0.05), 0, 1)
        h = band * path(f) * np.sinc(f * DIVIDER / CLOCK) * n / m
        basis = np.empty((self.n, len(self.q) + 1))
        for i, e in enumerate(np.eye(len(self.q))):
            basis[:, i] = np.fft.irfft(np.fft.rfft(np.interp(y, self.q, e), m)[:len(f)] * h, n)[:self.n]
        basis[:, -1] = 1
        self.full = basis
        basis = basis[start:-start]
        w, v = np.linalg.eigh(basis.T @ basis)
        use = w > w[-1] * 1e-8
        self.back = v[:, use] / np.sqrt(w[use])
        self.u = basis @ self.back
        g = np.fft.rfftfreq(self.n, 1 / fs)
        self.f = np.fft.rfft(x) * np.clip((BAND * 1.05 - g) / (BAND * 0.05), 0, 1)
        self.w = 2j * np.pi * np.fft.rfftfreq(self.n)

    def shifted(self, d):
        return np.fft.irfft(self.f * np.exp(self.w * d), self.n)

    def left(self, d):
        """描画を d 標本遅らせたときの (残り, d, 係数)"""
        xx = self.shifted(d)[self.a:-self.a]
        c = self.u.T @ xx
        return float(np.sqrt(max(0.0, 1 - c @ c / (xx @ xx)))), float(d), c

    def search(self, center, reach):
        """center の前後 reach 標本で詰める。(残り%, 遅れ 標本, 曲線)"""
        rough = [self.left(center + d) for d in np.arange(-reach, reach + .1, .5)]
        # 高い音では探す刻みが粗く、半周期ずれた谷の方が先に合って見えることがある。谷をいくつか詰めてから比べる
        valley = sorted((v for i, v in enumerate(rough) if v[0] <= min(w[0] for w in rough[max(0, i - 1):i + 2])), key=lambda v: v[0])[:6]
        found = []
        for best in valley:
            for step in (0.25, 0.05):
                best = min([best] + [self.left(best[1] + i * step) for i in range(-4, 5) if i], key=lambda v: v[0])
            found.append(best)
        best = min(found, key=lambda v: v[0])
        return best[0] * 100, best[1], self.back @ best[2]


def pieces(k, y, fs, ch=0, sec=0.5):
    """区間ごとの (区間, 録音, 描画)。録音の極性は返してある"""
    for s in k.segs:
        t0 = s['t0'] - LEAD
        n, m = lengths(int((min(s['t1'], s['t0'] + sec) - 0.005 - t0) * fs), fs)
        i, j = int(round((t0 + k.ofs) * fs)), int(round(t0 * RATE))
        yield s, -k.st[i:i + n, ch], y[j:j + m, ch]


def common_lag(k, y, fs, ch=0, straight=False):
    """録音全体に共通の遅れ（標本）。大きい音の頭だけで 1 区間ずつ求めた遅れの中央値。
    長く取ると、音の 1 周期ずれた所との差が薄まって取り違える"""
    grid = np.arange(int(REACH[0] * fs), int(REACH[1] * fs) + 1, 2)
    seg = [(x, z) for _, x, z in pieces(k, y, fs, ch, 0.03)]
    loud = max(np.mean(x ** 2) for x, _ in seg) / 30
    seg = [(x, z) for x, z in seg if np.mean(x ** 2) > loud and np.mean(z ** 2) > 1e-6]
    return int(np.median([grid[int(np.argmin([f.left(d)[0] for d in grid]))] for f in (Fit(x, z, fs, straight=straight) for x, z in seg[::len(seg) // 12 + 1])]))


def main():
    sys.stdout.reconfigure(encoding='utf-8')
    ap = argparse.ArgumentParser()
    ap.add_argument('part', choices=list(score.PARTS))
    ap.add_argument('wav')
    ap.add_argument('exe')
    ap.add_argument('--seg', nargs='+')
    ap.add_argument('--ch', type=int, default=0)
    ap.add_argument('--curve', action='store_true', help='求めた曲線も出す')
    ap.add_argument('--dac', action='store_true', help='エンジンの DAC の歪みを使い、曲線は当てはめない')
    a = ap.parse_args()
    k = analyze.Take(a.part, a.wav)
    delay = late(a.wav)
    fs, y = k.fs, render(a.part, a.exe, delay, dac=a.dac)
    for s in k.segs:
        d = delay.get(round(s['t0'], 6), 0)
        s['t0'], s['t1'] = s['t0'] + d, s['t1'] + d
    lag = common_lag(k, y, fs, a.ch, a.dac)
    print(f'共通の遅れ {lag / fs * 1000:+.2f} ms')
    for s, x, z in pieces(k, y, fs, a.ch):
        if a.seg and s['name'] not in a.seg:
            continue
        if np.sqrt(np.mean(z ** 2)) < 1e-5:
            print(f'{s["name"]:12s} 描画が無音')
            continue
        f = Fit(x, z, fs, straight=a.dac)
        e, d, c = f.search(lag, int(JITTER * fs))
        floor = k.noise / np.sqrt(np.mean(x[f.a:-f.a] ** 2)) * 100
        print(f'{s["name"]:12s} 残り {e:6.2f} %  床 {floor:5.2f} %  遅れ {(d - lag) / fs * 1000:+.3f} ms')
        if a.curve:
            zero = np.interp(0, f.q, c[:-1])
            print('    ' + ' '.join(f'{v:+.4f}:{w - zero:+.4f}' for v, w in zip(f.q, c)))


if __name__ == '__main__':
    main()
