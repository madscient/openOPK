// openOPK - YM7116 (OPK) / YM7129 (OPK2) sound generator
// Copyright (c) 2026 madscient
// SPDX-License-Identifier: MIT
//
// クラスの形とメソッドの約束は fmgen の FM::OPM に準じる。
//
//  bool Init(uint clock, uint rate, bool ip = false)
//      使う前に必ず呼ぶ。clock はチップのクロック (Hz)、rate は生成する PCM の標本化周波数 (Hz)。
//      ip は fmgen と引数を揃えるためのもので、値は使わない。成功すれば true
//  bool SetRate(uint clock, uint rate, bool ip = false)
//      クロックと標本化周波数を変える。鳴っている音は続く
//  void Reset()
//      レジスタと発音の状態を、チップのリセット直後に戻す
//  void SetReg(uint addr, uint data)
//      レジスタ addr ($00-$FF) に data を書く
//  uint GetReg(uint addr)
//      最後に書いた値を返す。実物のチップには読み出しの口が無い
//  uint ReadStatus()
//      常に 0。実物のチップにはステータスレジスタが無い
//  bool LoadRhythmSample(const char* path)
//      リズムの波形を WAV ファイルから読む。読むまでリズムは鳴らない。Init の前でも後でもよく、Reset では消えない
//      波形は、チップの中の波形の全体（番号 6 で鳴る音）を 1 本にしたもの。リニア PCM、16 ビット、モノラル、16384 標本。
//      1 標本は、$80-$83 の bit7 が 0 のときにクロック / 192 ごとに出る値 1 つに当たる。
//      鳴らすには $01 の bit0 を、左右の両方に出すには bit4 も 1 にする。bit4 が 0 だと左だけに出る。
//      値の目盛りは、FM の 1 音の最大を ±4084 とするもの。チップの中の値は符号付き 8 ビットで、その 64 倍（-8192〜+8128）に当たる。
//      短ければ残りは無音になる。ヘッダの標本化周波数は見ない
//      読めなければ false を返し、それまでの波形を保つ
//  void Mix(Sample* dest, int nsamples)
//      ステレオの PCM を nsamples 組合成し、dest に加算する。並びは L, R, L, R ...
//      dest には nsamples * 2 個ぶんの領域が要る。加算なので、要るなら先に 0 で埋める
//  void SetVolume(int db)
//      音量。単位は約 1/2 dB、標準は 0、上限は 20
//  void SetDACCurve(bool enable)
//      チップの DAC の歪みを掛けるかどうか。標準は false。Init では false に戻り、Reset では変わらない。true にすると、
//      実機の録音に近い音になる
//      歪みはチャンネルごとに掛けてから足す。FM の 1 音の最大は約 -5970〜+3560（左右の片方だけに出すと
//      -6900〜+4940）になり、鳴っている間は負の側に直流が乗る（基音の 11〜18%）。
//      小さい音は、掛けないときより 1.1〜3.5dB 小さくなる
//      値は YM7129 の測定から決めた
//  void SetChannelMask(uint mask)
//      1 のビットのチャンネルを消音する。bit 0-7 が FM の ch0-7、bit 8-11 がリズムの ch0-3

#ifndef OPENOPK_OPK_H
#define OPENOPK_OPK_H

#include <cstdint>
#include <memory>

namespace FM
{
#ifdef FM_SAMPLETYPE
	typedef FM_SAMPLETYPE Sample;
#else
	typedef int32_t Sample;
#endif

	class OPK
	{
	public:
		OPK();
		virtual ~OPK();
		OPK(const OPK&) = delete;
		OPK& operator=(const OPK&) = delete;

		bool Init(unsigned int clock, unsigned int rate, bool ip = false);
		bool SetRate(unsigned int clock, unsigned int rate, bool ip = false);
		void Reset();

		void SetReg(unsigned int addr, unsigned int data);
		unsigned int GetReg(unsigned int addr);
		unsigned int ReadStatus() { return 0; }

		bool LoadRhythmSample(const char* path);
		void Mix(Sample* dest, int nsamples);

		void SetVolume(int db);
		void SetDACCurve(bool enable);
		void SetChannelMask(unsigned int mask);

	private:
		struct Impl;
		std::unique_ptr<Impl> impl_;
	};

	class OPK2 : public OPK
	{
	};
}

#endif
