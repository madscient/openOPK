"""リズムの録音と、openOPK の描画を照合する。

    py rhythm_match.py PART WAV EXE RHYTHM.wav [--seg 名前[:開始ms:長さms] ...]

PART は rhythm・rhythm_rom・rhythm_gate・rhythm_test・rhythm_off。EXE は opkrender、RHYTHM.wav は rhythm_wave.py が作る波形。
match.py と違い、エンジンの DAC の歪みを掛けて描画し、区間ごとに合わせるのは時刻と大きさだけにする。大きさのずれ（dB）も結果として読める。
"""
import argparse
import sys
from concurrent.futures import ProcessPoolExecutor

import numpy as np

import analyze as A
import dac
import match as M
import score


def fit(job):
    name, x, z, fs, noise = job
    n, m = 2 * len(x), 2 * len(z)
    f = np.fft.rfftfreq(n, 1 / fs)
    band = np.clip((M.BAND * 1.05 - f) / (M.BAND * .05), 0, 1) * (f > 25)
    Y = np.fft.rfft(z, m)
    Y = np.concatenate((Y, np.zeros(max(0, len(f) - len(Y)))))[:len(f)]
    Y = Y * band * M.path(np.maximum(f, 1e-6)) * np.sinc(f * M.DIVIDER / M.CLOCK) * n / m
    X = np.fft.rfft(x, n) * band
    y = np.fft.irfft(X, n)[:len(x)]
    c = np.fft.irfft(X * np.conj(Y), n)
    w = int(.006 * fs)
    d0 = int(np.argmax(np.concatenate((c[-w:], c[:w + 1])))) - w
    best = (np.inf,)
    for d in d0 + np.arange(-1.5, 1.51, .05):
        r = np.fft.irfft(Y * np.exp(-2j * np.pi * f * d / fs), n)[:len(x)]
        g = r @ y / (r @ r)
        best = min(best, (np.std(y - g * r) / np.std(y), d, g))
    return name, best[0] * 100, noise / np.std(y) * 100, best[1] / fs * 1000, 20 * np.log10(abs(best[2]))


def main():
    sys.stdout.reconfigure(encoding='utf-8')
    ap = argparse.ArgumentParser()
    ap.add_argument('part', choices=[p for p in score.PARTS if p.startswith('rhythm')])
    ap.add_argument('wav')
    ap.add_argument('exe')
    ap.add_argument('rhythm')
    ap.add_argument('--seg', nargs='+', default=[])
    a = ap.parse_args()
    k, late = A.Take(a.part, a.wav), M.late(a.wav)
    y = M.render(a.part, a.exe, late, a.rhythm, dac=True) * 32768 / dac.ENGINE_SCALE
    for s in k.segs:
        shift = late.get(round(s['t0'], 6), 0)
        s['t0'] += shift
        s['t1'] += shift
    want = [v.split(':') for v in a.seg]
    jobs = []
    for s, rec, z in M.pieces(k, y, k.fs, sec=1.0):
        name = s['name']
        cuts = [(':'.join(v), float(v[1]) / 1000 + M.LEAD, float(v[2]) / 1000) for v in want if v[0] == name and len(v) == 3]
        if not want or [name] in want:
            cuts.append((name, 0, 9e9))
        for label, at, sec in cuts:
            r = rec[int(at * k.fs):int(min(at + sec, 1e3) * k.fs)]
            v = z[int(at * M.RATE):int(min(at + sec, 1e3) * M.RATE)]
            if np.abs(v).max() > 0:
                jobs.append((label, r, v, k.fs, k.noise))
            else:
                print(f'{label:24s} 描画は無音。録音は雑音の {np.std(r[int(max(0, M.LEAD - at) * k.fs):]) / k.noise:.2f} 倍')
    with ProcessPoolExecutor(4) as ex:
        for name, e, floor, d, g in ex.map(fit, jobs):
            print(f'{name:24s} 残り {e:5.1f} %  雑音の床 {floor:5.1f} %  時刻 {d:+.2f} ms  大きさ {g:+.2f} dB')


if __name__ == '__main__':
    main()
