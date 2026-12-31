// openOPK - チップの標本化周波数で動く合成部
// Copyright (c) 2026 madscient
// SPDX-License-Identifier: MIT

#ifndef OPENOPK_OPK_CORE_H
#define OPENOPK_OPK_CORE_H

#include <array>
#include <cstdint>
#include <vector>

namespace openopk
{
	// チップごとの定数。値の確度と出所は docs/registers.md
	struct ChipParams
	{
		int clockDivider;      // クロック / 標本化周波数
		int phaseBits;         // 位相 1 周のビット数。周波数 = F-number(9bit) * 2^BLK * MUL * fs / 2^phaseBits
	};

	extern const ChipParams kOpkParams;

	class Core
	{
	public:
		static constexpr int kChannels = 8;
		static constexpr int kRhythmChannels = 4;
		static constexpr int kRhythmLength = 16384;

		explicit Core(const ChipParams& params);

		void Reset();
		void Write(unsigned addr, unsigned data);
		unsigned Read(unsigned addr) const { return regs_[Address(addr)]; }
		void Clock(int32_t& left, int32_t& right);
		void SetMask(unsigned mask) { mask_ = mask; }
		void SetDacCurve(bool enable) { dacCurve_ = enable; }
		void SetRhythmWave(std::vector<int16_t> wave) { wave_ = std::move(wave); }
		int ClockDivider() const { return params_.clockDivider; }

	private:
		enum class Eg : uint8_t { Damp, Attack, Decay, Sustain, Release };

		struct Operator
		{
			uint32_t phase = 0;
			int fnum = 0;          // 10 ビット。レジスタの値の 2 倍
			uint8_t block = 0;
			uint8_t multiple = 1;  // 0.5 倍単位
			int level = kEgMax;
			Eg state = Eg::Release;
			int tl = 0;            // 0.1875dB 単位
			int sl = 0;            // 0.1875dB 単位
			uint8_t ar = 0, dr = 0, sr = 0;
			uint8_t rks = 0;
			bool half = false;
			bool vibrato = false;
		};

		struct Channel
		{
			Operator op[2];
			int feedback[2] = {};
			bool key = false;
		};

		struct Rhythm
		{
			bool key = false;
			bool playing = false;
			int number = 0;
			int count = 0;         // キーオンから進んだ標本の数。鳴り終わっても残る
			int phase = 0;         // 次の標本までの端数。1/6 標本単位
			int decay = 0;         // 音量に足す段。0〜7
			bool tap = false;       // count のうち、段を進めるビットの前の値
			bool stuck = false;     // $00 の bit5 を立ててからキーオンした。位置が飛び飛びに進む
			int value = 0;
			int last = 0;          // 1 つ前の標本
		};

		static constexpr int kEgMax = 511;

		static unsigned Address(unsigned addr) { return (addr & 0xf8) == 0x78 ? addr & 0xf7 : addr & 0xff; }       // $78-$7F は $70-$77 の写し
		void UpdateOperator(int ch, int op);
		void UpdatePitch(int ch);
		void ClockEg(Operator& o);
		uint32_t Step(const Operator& o) const;
		int Output(const Operator& o, int modulation) const;
		int RhythmSample(int number, int count) const;
		void StepRhythmDecay(Rhythm& r);
		void StepRhythm(Rhythm& r);
		int ClockRhythm(int ch);
		int FmDac(int v, bool oneSide) const;

		const ChipParams& params_;
		std::array<uint8_t, 256> regs_{};
		std::array<Channel, kChannels> ch_;
		std::array<Rhythm, kRhythmChannels> rhythm_;
		std::vector<int16_t> wave_;
		uint32_t counter_ = 0;     // EG とリズムのキーオフの刻み。キーオンでも $00 でも戻らない
		uint32_t vibrato_ = 0;     // ビブラートの位置は bit12-10。普段は counter_ と同じ速さで進み、$00 で別々になる

		unsigned mask_ = 0;
		bool dacCurve_ = false;
	};
}

#endif
