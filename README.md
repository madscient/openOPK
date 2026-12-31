# openOPK

ヤマハの FM 音源チップ OPK (YM7116) と OPK2 (YM7129) を模倣する、C++ の音源エンジン。
クラスの形とメソッドの約束は fmgen の `FM::OPM` に準じる。fmgen のコードは含まない。

ライセンスは [MIT](LICENSE)。

## 対応の範囲

| 部分 | 状態 |
|---|---|
| FM 8 チャンネル（2 オペレータ、ステレオ） | 使える。YM7129 の録音と波形で照合してある |
| チップの DAC の歪み | 選べる。標準は付けない |
| リズム 4 チャンネル | 使える。波形は同梱していないので、WAV ファイルを別に用意する（下の「リズムを鳴らす」） |
| YM7116 と YM7129 の違い | 区別しない。YM7116 の実物とは照合していない |

## 組み方

CMake 3.20 以降と C++17 のコンパイラが要る。MSVC と GCC 10 で組み、試験を通してある。

```
cmake -B build
cmake --build build --config Release
ctest --test-dir build -C Release
```

ほかの CMake プロジェクトからは `add_subdirectory` で取り込み、`openopk` をリンクする。
CMake を使わないなら、`src/` の 4 つのファイルをそのまま足せばよい。

## 使い方

```cpp
#include "opk.h"

FM::OPK2 chip;                      // YM7116 なら FM::OPK
chip.Init(3579545, 48000);          // クロックと、生成する PCM の標本化周波数

chip.SetReg(0x20, 0xff);            // モジュレータを絞りきり、キャリアだけの正弦波にする
chip.SetReg(0x32, 0xf0);            // AR = 15、DR = 0
chip.SetReg(0x42, 0x00);            // SL = 0、SR = 0（キーオンの間、同じ大きさで鳴り続ける）
chip.SetReg(0x22, 0x00);            // 音量は最大
chip.SetReg(0x70, 0xe0);            // 左右に出す
chip.SetReg(0x52, 0x90);            // BLK = 4、F-number = 258（約 440Hz）
chip.SetReg(0x62, 0x20);
chip.SetReg(0x12, 0x81);            // キーオン、MUL = 1

std::vector<FM::Sample> pcm(4800 * 2, 0);   // L, R, L, R ... の順。Mix は加算なので 0 で埋めておく
chip.Mix(pcm.data(), 4800);
```

- `FM::Sample` は 32 ビットの整数。1 音の最大は ±4084 で、16 ビットに収めるには使う側で頭打ちにする
- `Mix` は dest に**加算**する。ほかの音源と重ねるときはそのまま渡せる
- 1 つのオブジェクトを複数のスレッドから同時に呼ばない

## リズムを鳴らす

リズムの波形はチップの中の ROM にあり、このリポジトリには入っていない。読み込むまで、リズムのチャンネルは無音になる。

```cpp
chip.LoadRhythmSample("rhythm.wav");    // 読めなければ false
chip.SetReg(0x01, 0xff);                // リセットの後に 1 度書く。書かないとリズムは鳴らない
chip.SetReg(0x80, 0x10);                // ch0 を番号 1、音量は最大に
chip.SetReg(0x84, 0x01);                // ch0 を鳴らす。打ち直すときは、0 を書いてから 1 を書く
```

`rhythm.wav` は、リニア PCM、16 ビット、モノラルで 16384 標本。チップが番号 6 で鳴らす音の全体を 1 本にしたもので、番号 0〜5 の音もこの中から
切り出される。実物のチップの録音から作る道具が `tools/measure/rhythm_wave.py` にある。

## 実機の音の歪みを付ける

実物のチップの出力には、内蔵の DAC の歪みが乗る。標準では付けず、歪みの無い音を出す。付けるには、`Init` の後で 1 度呼ぶ。

```cpp
chip.SetDACCurve(true);
```

付けると、次のように変わる。

- 倍音が増える（最大の音量の正弦波で、2 倍音が約 −18dB、3 倍音が約 −20dB）
- 最大の音量の大きさは同じで、小さい音は 1.1〜3.0dB 小さくなる。FM の 1 音の範囲は約 −5970〜+3560 になる
- 鳴っている間、負の側に直流が乗る（振幅の 15〜17%）。要らなければ、混ぜた後に高域通過のフィルタを掛ける

歪みの値は、YM7129 の実物 1 個の測定から決めた。

---

メソッドの約束は [src/opk.h](src/opk.h) の先頭にある。レジスタの説明は [docs/registers.md](docs/registers.md)。
