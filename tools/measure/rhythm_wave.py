"""rhythm_rom の録音から、リズムの波形の全体を求めて WAV にする。

    py rhythm_wave.py rhythm_rom_1.wav OUT.wav

OUT.wav は FM::OPK::LoadRhythmSample にそのまま渡せる。中身はチップの ROM の複製なので、リポジトリには入れない。

番号 6 を遅い速さで鳴らした録音を使う。出力はクロック / 192 ごとに替わり、1 つおきに、標本そのものと、前後の標本の平均が出る。
"""
import argparse
import sys
import wave

import numpy as np

import analyze as A
import dac
import match as M

LENGTH = 16384
BEGIN = (8192, 8592, 10640, 11240, 14088)   # 番号 0〜4 の始まり
RATE = M.CLOCK / 192
HEAD = 400                                  # 音の前に取る出力の数
COUNT = HEAD + 2 * LENGTH + 432
LOWEST, HIGHEST = -128 * 64, 127 * 64       # ROM の値は 8 ビット。録音の雑音で外に出た分は、端で切る
VALUES = np.arange(LOWEST, HIGHEST + 1)
CURVE = np.maximum.accumulate(dac.output(VALUES, dac.RHYTHM) + np.arange(len(VALUES)) * 1e-9)


def spectrum(k, late, name):
    """1 打の出力の列のスペクトル。録音の経路と保持の分を戻し、出力の切れ目に合わせてある"""
    s = next(s for s in k.segs if s['name'] == name)
    t = s['t0'] + late.get(round(s['t0'], 6), 0) + k.ofs
    n = int(round(COUNT / RATE * k.fs))
    i = int((t - HEAD / RATE) * k.fs)
    x = -k.st[i:i + n, 0].astype(float)
    X = np.fft.rfft(x - x[:200].mean())
    f = np.arange(len(X)) * k.fs / n
    H = M.path(np.maximum(f, 1e-3))
    X = X * np.conj(H) / (np.abs(H) ** 2 + 1e-3) / np.maximum(np.sinc(f / RATE), .1)    # 10Hz より下は雑音が勝つので戻さない
    # 切れ目の位置は、折り返しの成分の位相に出る
    q = np.arange(int(9600 * n / k.fs), int(13500 * n / k.fs))
    phase = np.angle(np.sum(X[q] * X[COUNT - q]))
    return X[:COUNT // 2 + 1] * COUNT / n * np.exp(-1j * phase * np.arange(COUNT // 2 + 1) / COUNT)


def main():
    sys.stdout.reconfigure(encoding='utf-8')
    ap = argparse.ArgumentParser()
    ap.add_argument('wav')
    ap.add_argument('out')
    a = ap.parse_args()
    k, late = A.Take('rhythm_rom', a.wav), M.late(a.wav)

    hits, base = [], None
    for level, scale, weight in (('loud', 1, 1), ('soft', .375, .14)):      # 重みは雑音の大きさの 2 乗の逆数
        for i in range(3):
            y = np.fft.irfft(spectrum(k, late, f'slow_{level}_{i}'), COUNT)
            base = y if base is None else base
            d = int(np.argmax(np.fft.irfft(np.fft.rfft(base) * np.conj(np.fft.rfft(y)), COUNT)))
            hits.append((np.roll(y, d), scale, weight))
    values = lambda drift: sum(w * np.interp(y - drift(y), CURVE, VALUES) / s for y, s, w in hits) / sum(w for *_, w in hits)
    p = values(lambda y: 0)

    # 標本と平均のどちらの並びか
    odd = [np.std(p[1 + e:-1:2] - (p[e:-2:2] + p[2 + e::2][:len(p[1 + e:-1:2])]) / 2) for e in (0, 1)]
    e = int(np.argmin(odd))
    print(f'間の出力と、前後の平均の差 {odd[e]:.0f}（逆の並びなら {odd[1 - e]:.0f}）')

    # 波形の頭は小さい音で始まり、雑音に埋もれて見つからない。番号 0〜4 の音は、どれも平らな数標本で始まるので、
    # 5 か所すべてが、前の音の終わりから平らな所へ飛ぶ境目になる位置を探す
    def edges(h):
        return sum(np.log((abs(p[e::2][h + b] - p[e::2][h + b - 1]) + 30) / (np.ptp(p[e::2][h + b:h + b + 4]) + 30)) for b in BEGIN)

    near = range(HEAD // 2 - 60, HEAD // 2 + 60)
    score = [edges(h) for h in near]
    order = np.argsort(score)[::-1]
    head = near[order[0]]
    print(f'頭の位置 {head - HEAD // 2:+d}（境目の強さ {score[order[0]]:.1f}、2 番目 {score[order[1]]:.1f}）')
    # 10Hz より下は録音に残らず、値が数 LSB ゆっくり浮き沈みする。番号の始まりの数標本と、鳴る前と後は 0 と分かっているので、
    # そこでのずれを結んで引く
    def drift(y):
        x = y[e::2]
        at = [head - 30, *(head + b + 1.5 for b in BEGIN), head + LENGTH + 40]
        off = [x[head - 60:head].mean(), *(x[head + b:head + b + 4].mean() for b in BEGIN), x[head + LENGTH + 10:head + LENGTH + 70].mean()]
        return np.interp((np.arange(len(y)) - e) / 2, at, off)

    p = values(drift)
    x, mid = p[e::2], p[e + 1::2]
    n = min(len(x), len(mid))
    seen, x, mid = x[:n], x[:n].copy(), mid[:n]
    for _ in range(30):
        r = (x + np.append(x[1:], 0)) / 2 - mid
        x -= .6 * ((x - seen) + (r + np.append(0, r[:-1])) / 2)
    out = np.round(np.clip(x[head:head + LENGTH], LOWEST, HIGHEST)).astype('<i2')
    print(f'範囲 {out.min()}〜{out.max()}')
    with wave.open(a.out, 'wb') as o:
        o.setnchannels(1)
        o.setsampwidth(2)
        o.setframerate(round(RATE))
        o.writeframes(out.tobytes())


if __name__ == '__main__':
    main()
