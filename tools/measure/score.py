"""YM7116 / YM7129 に送る測定用の譜面。

    py score.py list                 譜面の一覧と長さ
    py score.py plan PART [FILE]     書き込みの列を「秒 レジスタ 値」で出す（opkrender に渡す形）

譜面は (events, segs, end)。
  events  [(秒, レジスタ, 値)]
  segs    [{'name', 't0', 't1', ...}]。t0 はキーオン、t1 はキーオフかその区間の終わり。残りのキーは解析に渡す条件
"""
import sys

STEP = 1.0e-3       # 書き込み 1 件の間隔（秒）
LEAD = 0.6          # 頭の無音。雑音の床をここで測る

CH_OFS = (0x0, 0x1, 0x4, 0x5, 0x8, 0x9, 0xC, 0xD)
MOD, CAR = 0, 2


class Score:
    def __init__(self):
        self.t = LEAD
        self.ev = []
        self.segs = []

    def w(self, *pairs):
        for r, v in pairs:
            self.ev.append((round(self.t, 6), r, v))
            self.t += STEP

    def wait(self, sec):
        self.t += sec

    def op(self, ch, op, mul=1, tl=0, ar=15, dr=0, sl=0, sr=0, vib=0, ws=0, b4=0):
        o = CH_OFS[ch] + op
        self.w((0x10 + o, vib << 6 | ws << 5 | b4 << 4 | mul), (0x20 + o, tl), (0x30 + o, ar << 4 | dr), (0x40 + o, sl << 4 | sr))

    def freq(self, ch, blk, fn, low=0, op=CAR):
        """fn は 9 ビット。low は $6x の下位 4 ビット"""
        o = CH_OFS[ch] + op
        self.w((0x50 + o, blk << 5 | fn >> 4), (0x60 + o, (fn & 15) << 4 | low))

    def ctl(self, ch, link=1, pan=3, fb=0):
        self.w((0x70 + ch, link << 7 | pan << 5 | fb))

    def key(self, ch, on, mul=1, vib=0, ws=0, b4=0):
        self.w((0x12 + CH_OFS[ch], on << 7 | vib << 6 | ws << 5 | b4 << 4 | mul))

    def quiet(self, ch, mul=1, gap=0.12):
        """リリースを最速にして止める"""
        o = CH_OFS[ch]
        self.w((0x40 + o, 0x0F), (0x42 + o, 0x0F))
        self.key(ch, 0, mul)
        self.wait(gap)

    def seg(self, name, t0, t1=None, **kw):
        self.segs.append({'name': name, 't0': t0, 't1': self.t if t1 is None else t1, **kw})

    def done(self):
        self.wait(0.3)
        return self.ev, self.segs, self.t


def tone(s, name, sec, ch=0, blk=4, fn=320, low=0, mul=1, vol=0x10, gap=0.12, **kw):
    """モジュレータを絞りきった正弦波を 1 音"""
    s.op(ch, MOD, tl=0xFF)
    s.op(ch, CAR, mul=mul, tl=vol)
    s.ctl(ch)
    s.freq(ch, blk, fn, low)
    t0 = s.t
    s.key(ch, 1, mul)
    s.wait(sec)
    s.seg(name, t0, blk=blk, fn=fn, low=low, mul=mul, vol=vol, **kw)
    s.quiet(ch, mul, gap)


def smoke():
    """$01 を書かなくても鳴るか、書くと何が変わるか"""
    s = Score()
    tone(s, 'no01', 0.5)
    s.w((0x01, 0xFF))
    tone(s, '01=FF', 0.5)
    s.w((0x01, 0x00))
    tone(s, '01=00', 0.5)
    s.w((0x01, 0xFF))
    for ch in range(8):
        tone(s, f'ch{ch}', 0.25, ch=ch, fn=280 + 20 * ch)
    for pan in (1, 2, 0):
        s.op(0, MOD, tl=0xFF)
        s.op(0, CAR, tl=0x10)
        s.ctl(0, pan=pan)
        s.freq(0, 4, 320)
        t0 = s.t
        s.key(0, 1)
        s.wait(0.3)
        s.seg(f'pan{pan}', t0, blk=4, fn=320, mul=1)
        s.quiet(0)
    return s.done()


def pitch():
    """F-number の式、$6x の下位 4 ビット、倍率"""
    s = Score()
    s.w((0x01, 0xFF))
    for blk in range(8):
        tone(s, f'blk{blk}', 0.7 if blk < 3 else 0.4, blk=blk, fn=320)
    for fn in (256, 257, 258, 260, 264, 288, 352, 384, 448, 511):
        tone(s, f'fn{fn}', 0.4, blk=5, fn=fn)
    for fn in (1, 2, 5, 10, 20, 40, 80, 160):
        tone(s, f'small{fn}', 0.7 if fn < 10 else 0.4, blk=7, fn=fn)
    for low in (0, 1, 2, 4, 8, 15):
        tone(s, f'low{low}', 0.6, blk=6, fn=320, low=low)
    for blk in (0, 1, 2):
        for fn in (301, 303, 309):
            tone(s, f'round{blk}_{fn}', 0.8, blk=blk, fn=fn)
    for mul in range(16):
        tone(s, f'mul{mul}', 0.4, blk=2, fn=320, mul=mul)
    return s.done()


def fm(s, name, sec, link, mod, car, tl=0x50, mmul=1, cmul=1, vol=0x10, fb=0, mws=0, cws=0, ch=0, order='mc', **kw):
    s.op(ch, MOD, mul=mmul, tl=tl, ws=mws)
    s.op(ch, CAR, mul=cmul, tl=vol, ws=cws)
    s.ctl(ch, link=link, fb=fb)
    for o in order:
        if o == 'm':
            s.freq(ch, *mod, op=MOD)
        else:
            s.freq(ch, *car, op=CAR)
    t0 = s.t
    s.key(ch, 1, cmul, ws=cws)
    s.wait(sec)
    s.seg(name, t0, link=link, mod=mod, car=car, tl=tl, mmul=mmul, cmul=cmul, vol=vol, fb=fb, mws=mws, cws=cws, **kw)
    s.quiet(ch, cmul)


def indep():
    """$70 の bit7 と、$50 台・$60 台のモジュレータ側の番地の関係"""
    s = Score()
    s.w((0x01, 0xFF))
    C, M = (4, 320), (3, 400)
    for link in (1, 0):
        for order in ('mc', 'cm'):
            fm(s, f'link{link}_{order}', 0.6, link, M, C, order=order)
    # モジュレータを絞りきり、キャリアの音程が $50 への書き込みで動くかだけを見る
    for link in (1, 0):
        fm(s, f'mirror{link}', 0.6, link, M, C, tl=0xFF, order='cm')
    # 鳴っている間に bit7 を切り替える
    s.op(0, MOD, tl=0x50)
    s.op(0, CAR, tl=0x10)
    s.ctl(0, link=1)
    s.freq(0, *M, op=MOD)
    s.freq(0, *C, op=CAR)
    t0 = s.t
    s.key(0, 1)
    for link in (1, 0, 1, 0):
        s.ctl(0, link=link)
        t = s.t
        s.wait(0.5)
        s.seg(f'live{link}_{len(s.segs)}', t, link=link, mod=M, car=C, tl=0x50)
    s.quiet(0)
    return s.done()


def alias():
    """標本化周波数。強く変調した高い音の倍音が、折り返して出る位置から求める"""
    s = Score()
    s.w((0x01, 0xFF))
    for blk, fn in ((5, 400), (5, 470), (6, 290), (6, 370)):
        fm(s, f'alias{blk}_{fn}', 0.8, 1, (blk, fn), (blk, fn), tl=0x10)
    for blk, fn in ((7, 300), (7, 360), (7, 420), (7, 480)):
        tone(s, f'image{blk}_{fn}', 0.8, blk=blk, fn=fn, vol=0)
    return s.done()


def level():
    """キャリアの音量とモジュレータの TL の刻み"""
    s = Score()
    s.w((0x01, 0xFF))
    for v in (0, 1, 2, 3, 4, 6, 8, 12, 16, 24, 32, 48, 64, 80):
        tone(s, f'vol{v}', 0.35, vol=v)
    for tl in (0xFF, 0xC0, 0xA0, 0x90, 0x80, 0x70, 0x60, 0x61, 0x62, 0x63, 0x64, 0x68, 0x58, 0x50, 0x48, 0x40, 0x30, 0x20, 0x10, 0x00):
        fm(s, f'tl{tl:02X}', 0.35, 1, (4, 320), (4, 320), tl=tl, mmul=3)
    return s.done()


def env_decay():
    """DR の速さ（bit4 = 0、低い音）と、SL の刻み"""
    s = Score()
    s.w((0x01, 0xFF))
    for dr in range(1, 16):
        s.op(0, MOD, tl=0xFF)
        s.op(0, CAR, tl=0, dr=dr, sl=15)
        s.ctl(0)
        s.freq(0, 4, 320)
        t0 = s.t
        s.key(0, 1)
        s.wait(2.4 if dr < 5 else 1.6 if dr < 7 else 0.8)
        s.seg(f'dr{dr}', t0, blk=4, fn=320, mul=1, rate=dr)
        s.quiet(0)
    for sl in range(16):
        s.op(0, MOD, tl=0xFF)
        s.op(0, CAR, tl=0, dr=14, sl=sl, sr=0)
        s.ctl(0)
        s.freq(0, 4, 320)
        t0 = s.t
        s.key(0, 1)
        s.wait(0.45)
        s.seg(f'sl{sl}', t0, blk=4, fn=320, mul=1, sl=sl)
        s.quiet(0)
    return s.done()


def env_scale():
    """$1x の bit4 と、音の高さによる速さの変わり方"""
    s = Score()
    s.w((0x01, 0xFF))
    for b4 in (0, 1):
        for blk, fn in ((1, 320), (2, 320), (3, 320), (4, 256), (4, 320), (4, 384), (4, 448), (5, 320), (6, 320), (7, 300)):
            s.op(0, MOD, tl=0xFF)
            s.op(0, CAR, tl=0, dr=7, sl=15, b4=b4)
            s.ctl(0)
            s.freq(0, blk, fn)
            t0 = s.t
            s.key(0, 1, b4=b4)
            s.wait(0.9)
            s.seg(f'b4{b4}_{blk}_{fn}', t0, blk=blk, fn=fn, mul=1, b4=b4, rate=7)
            s.quiet(0)
    return s.done()


def env_attack():
    """AR の速さ"""
    s = Score()
    s.w((0x01, 0xFF))
    for ar in range(1, 16):
        s.op(0, MOD, tl=0xFF)
        s.op(0, CAR, tl=0, ar=ar)
        s.ctl(0)
        s.freq(0, 5, 320)
        t0 = s.t
        s.key(0, 1)
        s.wait(3.0 if ar < 3 else 2.0 if ar < 5 else 0.7)
        s.seg(f'ar{ar}', t0, blk=5, fn=320, mul=1, rate=ar)
        s.quiet(0)
    return s.done()


def env_release():
    """$4x の下位がキーオン中は SR、キーオフ後は RR として働くか。DP（$2x の bit7）の働き"""
    s = Score()
    s.w((0x01, 0xFF))
    for r in range(1, 16):
        s.op(0, MOD, tl=0xFF)
        s.op(0, CAR, tl=0)
        s.ctl(0)
        s.freq(0, 4, 320)
        s.key(0, 1)
        s.wait(0.15)
        s.w((0x42, r))
        s.key(0, 0)
        t0 = s.t
        s.wait(1.6 if r < 5 else 1.0 if r < 7 else 0.5)
        s.seg(f'rr{r}', t0, blk=4, fn=320, mul=1, rate=r)
        s.quiet(0)
    for r in (0, 3, 5, 7, 9):
        s.op(0, MOD, tl=0xFF)
        s.op(0, CAR, tl=0, dr=15, sl=2, sr=r)
        s.ctl(0)
        s.freq(0, 4, 320)
        t0 = s.t
        s.key(0, 1)
        s.wait(1.0)
        s.seg(f'sr{r}', t0, blk=4, fn=320, mul=1, rate=r)
        s.quiet(0)
    for dp in (0, 1):
        for on in (1, 0):
            s.op(0, MOD, tl=0xFF)
            s.op(0, CAR, tl=0, sr=0)
            s.ctl(0)
            s.freq(0, 4, 320)
            s.key(0, 1)
            s.wait(0.2)
            if not on:
                s.w((0x42, 0x05))
                s.key(0, 0)
            s.w((0x22, dp << 7))
            t0 = s.t
            s.wait(0.6)
            s.seg(f'dp{dp}_kon{on}', t0, blk=4, fn=320, mul=1, dp=dp, kon=on)
            s.w((0x22, 0))
            s.quiet(0)
    return s.done()


def wave():
    """WS と FB。ビブラートの速さと深さ"""
    s = Score()
    s.w((0x01, 0xFF))
    for cws in (0, 1):
        fm(s, f'cws{cws}', 0.4, 1, (4, 320), (4, 320), tl=0xFF, cws=cws)
    for mws in (0, 1):
        fm(s, f'mws{mws}', 0.4, 1, (4, 320), (4, 320), tl=0x40, mws=mws)
    for tl in (0x40, 0x10):
        for fb in range(8):
            fm(s, f'fb{fb}_{tl:02X}', 0.4, 1, (4, 320), (4, 320), tl=tl, fb=fb)
    for blk, fn in ((4, 320), (4, 480), (6, 320)):
        s.op(0, MOD, tl=0xFF)
        s.op(0, CAR, tl=0x10, vib=1)
        s.ctl(0)
        s.freq(0, blk, fn)
        t0 = s.t
        s.key(0, 1, vib=1)
        s.wait(1.5)
        s.seg(f'vib{blk}_{fn}', t0, blk=blk, fn=fn, mul=1)
        s.quiet(0)
    return s.done()


def rhythm():
    """リズムの番号、出力の速さ、音量、トリガの極性"""
    s = Score()
    s.w((0x01, 0xFF), (0x84, 0x0F))
    s.wait(0.3)

    def hit(name, ch, v, sec, **kw):
        s.w((0x80 + ch, v))
        t0 = s.t
        s.w((0x84, 0x0F & ~(1 << ch)), (0x84, 0x0F))
        s.wait(sec)
        s.seg(name, t0, value=v, **kw)

    for slow in (0, 1):
        for num in range(8):
            hit(f'num{num}_{"slow" if slow else "fast"}', 0, slow << 7 | num << 4, 4.0 if num > 5 else 1.2, num=num, slow=slow)
    for vol in range(16):
        hit(f'vol{vol}', 0, 1 << 4 | vol, 0.4, num=1, vol=vol)
    for ch in range(4):
        hit(f'ch{ch}', ch, 1 << 4, 0.4, num=1)
    # 立てたままにしたとき、下ろした側で鳴るのか上げた側で鳴るのか
    s.w((0x80, 0x10), (0x84, 0x0E))
    t0 = s.t
    s.wait(0.5)
    s.seg('hold_low', t0)
    s.w((0x84, 0x0F))
    t0 = s.t
    s.wait(0.5)
    s.seg('back_high', t0)
    return s.done()


def tl_edge():
    """TL の上の端。0xC0 までは刻みどおりで、0xFF は漏れない。その間"""
    s = Score()
    for tl in (0xC0, 0xD0, 0xE0, 0xE8, 0xF0, 0xF8, 0xFC, 0xFE, 0xFF):
        tone(s, f'car{tl:02X}', 0.35, vol=tl)
        fm(s, f'mod{tl:02X}', 0.35, 1, (4, 320), (4, 320), tl=tl, mmul=3)
    return s.done()


def channels():
    """チャンネルごとの計算の順番。強いフィードバックは、1 標本や 1 目盛の違いで別の波形になる"""
    s = Score()
    for ch in range(8):
        fm(s, f'fb_ch{ch}', 0.3, 1, (4, 320), (4, 320), tl=0x10, fb=6, ch=ch)
        fm(s, f'mul_ch{ch}', 0.3, 1, (4, 320), (4, 320), tl=0x40, mmul=3, ch=ch)
    return s.done()


def mix():
    """重ねた音が、足してから出力の曲線を通るか。8 音で頭打ちになるか"""
    s = Score()
    fns = (320, 350, 390, 430, 470, 500, 280, 300)
    for name, n, vol in (('two', 2, 0), ('four', 4, 8), ('eight_soft', 8, 0x20), ('eight_loud', 8, 0)):
        for ch in range(n):
            s.op(ch, MOD, tl=0xFF)
            s.op(ch, CAR, tl=vol)
            s.ctl(ch)
            s.freq(ch, 4, fns[ch])
        t0 = s.t
        for ch in range(n):
            s.key(ch, 1)
        s.wait(0.4)
        s.seg(name, t0, count=n, vol=vol)
        for ch in range(n):
            s.quiet(ch, gap=0)
        s.wait(0.15)
    return s.done()


def rekey():
    """鳴っている途中のキーオン。位相と音量がどこから始まるか。モジュレータのエンベロープ"""
    s = Score()
    for name, ar, off, gap in (('slow', 6, 1, 0.05), ('snap', 15, 1, 0.05), ('quick', 6, 1, 0.0), ('same', 6, 0, 0.0)):
        s.op(0, MOD, tl=0xFF)
        s.op(0, CAR, tl=0x10, ar=ar, dr=5, sl=2, sr=4)
        s.ctl(0)
        s.freq(0, 4, 320)
        t0 = s.t
        s.key(0, 1)
        s.wait(0.15)
        if off:
            s.key(0, 0)
            s.wait(gap)
        s.key(0, 1)
        s.wait(0.25)
        s.seg(name, t0, blk=4, fn=320, mul=1)
        s.quiet(0)
    s.op(0, MOD, tl=0x20, ar=7, dr=6, sl=3, sr=5, mul=2)
    s.op(0, CAR, tl=0x10)
    s.ctl(0)
    s.freq(0, 4, 320)
    t0 = s.t
    s.key(0, 1)
    s.wait(0.4)
    s.key(0, 0)
    s.wait(0.05)
    s.seg('modenv', t0, blk=4, fn=320, mul=1)
    s.quiet(0)
    return s.done()


def scale_low():
    """F-number の最上位が 0 のときの KSR。速い AR。低い音の、位相の最下位ビット"""
    s = Score()
    for b4 in (0, 1):
        for blk, fn in ((4, 200), (6, 200), (7, 200)):
            s.op(0, MOD, tl=0xFF)
            s.op(0, CAR, tl=0, dr=6, sl=15, b4=b4)
            s.ctl(0)
            s.freq(0, blk, fn)
            t0 = s.t
            s.key(0, 1, b4=b4)
            s.wait(0.5)
            s.seg(f'b4{b4}_{blk}_{fn}', t0, blk=blk, fn=fn, mul=1, b4=b4, rate=6)
            s.quiet(0)
    for ar in (8, 10, 11, 12, 13, 14):
        s.op(0, MOD, tl=0xFF)
        s.op(0, CAR, tl=0x10, ar=ar, b4=1)
        s.ctl(0)
        s.freq(0, 7, 320)
        t0 = s.t
        s.key(0, 1, b4=1)
        s.wait(0.15)
        s.seg(f'fast_ar{ar}', t0, blk=7, fn=320, mul=1, rate=ar)
        s.quiet(0)
    for blk, fn in ((0, 301), (0, 303), (1, 301)):
        tone(s, f'half{blk}_{fn}', 0.8, blk=blk, fn=fn, mul=0, vol=0)
    return s.done()


def bits():
    """役割の分かっていないビットと番地。減衰とビブラートの付いた音を鳴らし、書いた後で変わるかを見る"""
    s = Score()

    def probe(name, before=(), after=(), undo=()):
        s.op(0, MOD, tl=0x40, mul=2, dr=3, sl=15)
        s.op(0, CAR, tl=0x10, vib=1, dr=4, sl=15)
        s.ctl(0, fb=4)
        s.freq(0, 4, 320)
        s.w(*before)
        t0 = s.t
        s.key(0, 1, vib=1)
        s.wait(0.1)
        s.w(*after)
        s.wait(0.3)
        s.seg(name, t0, blk=4, fn=320, mul=1)
        s.w(*undo)
        s.quiet(0)

    probe('plain')
    probe('mod_b7', before=((0x10, 0x82),))
    probe('ctl_b3', before=((0x70, 0xEC),))
    probe('ctl_b4', before=((0x70, 0xF4),))
    for b in range(8):
        probe(f'test{1 << b:02X}', after=((0x01, 1 << b),), undo=((0x01, 0),))
    probe('testFF', after=((0x01, 0xFF),), undo=((0x01, 0),))
    rest = [0x00, *range(0x02, 0x10), *range(0x78, 0x80), *range(0x85, 0x100, 5)]
    probe('others', after=[(r, 0xFF) for r in rest], undo=[(r, 0) for r in rest])
    return s.done()


def rhythm_rom():
    """リズムの波形の全体。番号 6 は ROM を頭から通して鳴らす。平均するために繰り返す"""
    s = Score()
    s.w((0x01, 0xFF), *((0x80 + c, 0x0F) for c in range(4)), (0x84, 0x0F))
    s.wait(0.2)

    def hit(name, values, sec, **kw):
        bits = 0
        for ch, v in enumerate(values):
            s.w((0x80 + ch, v))
            bits |= 1 << ch
        s.w((0x84, 0x0F & ~bits))
        t0 = s.t
        s.w((0x84, 0x0F))
        s.wait(sec)
        s.seg(name, t0, values=values, **kw)

    for i in range(3):
        hit(f'slow_loud_{i}', (0xE0,), 1.85)
        hit(f'slow_soft_{i}', (0xE3,), 1.85)
    for i in range(2):
        hit(f'fast_{i}', (0x62,), 0.95)
    # 同じ 1 回の書き込みで始めるので、番号ごとの開始位置が標本の単位で決まる
    for n in range(6):
        hit(f'with{n}', (0xE4, 0x80 | n << 4 | 1), 0.5, num=n)
    return s.done()


def rhythm_step():
    """リズムの波形の値の刻み。番号 6 を何度も鳴らして平均する。遅い打と速い打で、同じ標本が違う周波数に出る"""
    s = Score()
    s.w((0x01, 0xFF), *((0x80 + c, 0x0F) for c in range(4)), (0x84, 0x0F))
    s.wait(0.2)
    for name, value, count, sec in (('slow', 0xE0, 24, 1.85), ('fast', 0x60, 10, 0.97)):
        for i in range(count):
            s.w((0x80, value), (0x84, 0x0E))
            t0 = s.t
            s.w((0x84, 0x0F))
            s.wait(sec)
            s.seg(f'{name}_{i}', t0)
    return s.done()


def rhythm_gate():
    """リズムを途中で止められるか。鳴っている間の書き込みの効き方"""
    s = Score()
    s.w((0x01, 0xFF), *((0x80 + c, 0x0F) for c in range(4)), (0x84, 0x0F))
    s.wait(0.2)

    def start(v):
        s.w((0x80, v), (0x84, 0x0E))
        t0 = s.t
        s.w((0x84, 0x0F))
        s.wait(0.1)
        return t0

    for name, then in (('cut', ((0x84, 0x0E),)), ('rewrite', ((0x84, 0x0F),)), ('softer', ((0x80, 0xE8),)),
                       ('other_number', ((0x80, 0x91),)), ('faster', ((0x80, 0x61),))):
        t0 = start(0xE1)
        t = s.t
        s.w(*then)
        s.wait(0.3)
        s.seg(name, t0, change=round(t - t0, 6))
        s.w((0x80, 0x0F), (0x84, 0x0F))
        s.wait(1.6)
    return s.done()


def rhythm_test():
    """$01 のどのビットがリズムを鳴らすか。鳴っている間に 0 にすると止まるか"""
    s = Score()

    def hit(name, sec=0.35, **kw):
        s.w((0x80, 0x10), (0x84, 0x0E))
        t0 = s.t
        s.w((0x84, 0x0F))
        s.wait(sec)
        s.seg(name, t0, **kw)

    s.w(*((0x80 + c, 0x0F) for c in range(1, 4)))
    hit('reset')
    for v in (0x00, *(1 << b for b in range(8)), 0xFF):
        s.w((0x01, v))
        hit(f'x{v:02X}', value=v)
    # 0xFF から 1 ビットずつ落とす
    for b in range(8):
        s.w((0x01, 0xFF & ~(1 << b)))
        hit(f'without{1 << b:02X}', value=0xFF & ~(1 << b))
    s.w((0x01, 0xFF), (0x80, 0xE0), (0x84, 0x0E))
    t0 = s.t
    s.w((0x84, 0x0F))
    s.wait(0.1)
    s.w((0x01, 0x00))
    s.wait(0.1)
    s.w((0x01, 0xFF))
    s.wait(0.2)
    s.seg('off_on', t0)
    s.w((0x80, 0x0F), (0x84, 0x0E), (0x84, 0x0F))
    return s.done()


def edges():
    """エンベロープの端：AR が 0 と 1、RR が 0 のキーオフ、M と C が別々に消えるときの打ち直し"""
    s = Score()
    s.w((0x01, 0xFF))
    for ar in (0, 1):
        s.op(0, MOD, tl=0xFF)
        s.op(0, CAR, ar=ar, b4=1)
        s.ctl(0)
        s.freq(0, 7, 320)
        t0 = s.t
        s.key(0, 1, b4=1)
        s.wait(0.6)
        s.seg(f'ar{ar}', t0, blk=7, fn=320, mul=1, rate=ar)
        s.quiet(0)
    s.op(0, MOD, tl=0xFF)
    s.op(0, CAR, tl=0x10)
    s.ctl(0)
    s.freq(0, 4, 320)
    t0 = s.t
    s.key(0, 1)
    s.wait(0.1)
    s.key(0, 0)
    s.wait(0.3)
    s.seg('rr0', t0, blk=4, fn=320, mul=1)
    s.quiet(0)
    # 片方だけ先に減衰させておき、鳴ったまま打ち直す
    for name, m, c in (('both', {}, {}), ('mod_low', dict(dr=9, sl=12), {}), ('car_low', {}, dict(dr=9, sl=8))):
        s.op(0, MOD, tl=0x28, **m)
        s.op(0, CAR, tl=0x10, **c)
        s.ctl(0)
        s.freq(0, 4, 320)
        t0 = s.t
        s.key(0, 1)
        s.wait(0.12)
        s.key(0, 0)
        s.key(0, 1)
        t1 = s.t
        s.wait(0.12)
        s.seg(name, t0, blk=4, fn=320, mul=1, again=round(t1 - t0, 6))
        s.quiet(0)
    return s.done()


def rhythm_off():
    """リズムのキーオフの段。何から数えて 7 段か、速さで間隔が変わるか。終わりを越えた音がどこで止まるか"""
    s = Score()
    s.w((0x01, 0xFF), *((0x80 + c, 0x0F) for c in range(4)), (0x84, 0x0E))
    # 音量、キーオフまでに下がった段、段を進めるビットの前の値を、1 つずつ変える
    for name, slow, num, vol, hold in (('plain', 1, 6, 0, 0.1), ('vol2', 1, 6, 2, 0.1), ('vol4', 1, 6, 4, 0.1), ('dropped', 1, 1, 0, 0.12),
                                       ('dropped5', 1, 5, 0, 0.36), ('bit', 1, 6, 0, 1.0), ('fast', 0, 6, 0, 0.05), ('fast2', 0, 6, 0, 0.06),
                                       ('fast_vol2', 0, 6, 2, 0.05), ('fast_dropped', 0, 5, 0, 0.18)):
        for i in range(2):
            s.w((0x80, slow << 7 | num << 4 | vol), (0x84, 0x0F))
            t0 = s.t - STEP
            s.wait(hold)
            off = s.t
            s.w((0x84, 0x0E))
            s.wait(0.06)
            s.seg(f'{name}_{i}', t0, off=round(off - t0, 6))
            s.wait(0.05)
    # 番号 3 が鳴り終わった後の 4 は、終わりを越えた所から鳴り出す
    s.w((0x80, 0x30), (0x84, 0x0F))
    t0 = s.t - STEP
    s.wait(0.3)
    change = s.t
    s.w((0x80, 0x40))
    s.wait(2.2)
    s.seg('beyond', t0, change=round(change - t0, 6))
    s.w((0x84, 0x0E))
    return s.done()


def rekey_ar():
    """鳴っている途中のキーオンで、AR が 15 でないとき。M と C の片方だけを先に小さくしておく"""
    s = Score()
    s.w((0x01, 0xFF))
    for name, m, c in (('both', dict(ar=9), dict(ar=9)), ('mod', dict(ar=9), {}), ('car', {}, dict(ar=9)),
                       ('mod_low', dict(ar=9, dr=9, sl=12), {}), ('car_low', dict(ar=9), dict(dr=9, sl=8)), ('slow', dict(ar=6), dict(ar=6))):
        s.op(0, MOD, tl=0x28, **m)
        s.op(0, CAR, tl=0x10, **c)
        s.ctl(0)
        s.freq(0, 4, 320)
        t0 = s.t
        s.key(0, 1)
        s.wait(0.15)
        s.key(0, 0)
        s.key(0, 1)
        t1 = s.t
        s.wait(0.2)
        s.seg(name, t0, blk=4, fn=320, mul=1, again=round(t1 - t0, 6))
        s.quiet(0)
    return s.done()


PARTS = {f.__name__: f for f in (smoke, pitch, indep, alias, level, env_decay, env_scale, env_attack, env_release, wave, rhythm,
                                 tl_edge, channels, mix, rekey, scale_low, bits, rhythm_rom, rhythm_step, rhythm_gate, rhythm_test, edges,
                                 rhythm_off, rekey_ar)}


def main():
    sys.stdout.reconfigure(encoding='utf-8')
    if len(sys.argv) >= 3 and sys.argv[1] == 'plan':
        ev, segs, end = PARTS[sys.argv[2]]()
        text = ''.join(f'{t:.6f} {r:02x} {v:02x}\n' for t, r, v in ev) + f'{end:.6f} end\n'
        if len(sys.argv) > 3:
            open(sys.argv[3], 'w', encoding='ascii', newline='\n').write(text)
        else:
            print(text, end='')
    elif sys.argv[1:] == ['list']:
        for name, f in PARTS.items():
            ev, segs, end = f()
            assert all(0 <= r <= 0xFF and 0 <= v <= 0xFF for _, r, v in ev)
            print(f'{name:12s} {end:5.1f} 秒  書き込み {len(ev):4d}  区間 {len(segs):3d}  {f.__doc__.strip().splitlines()[0]}')
    else:
        sys.exit(__doc__)


if __name__ == '__main__':
    main()
