// openOPK - チップの標本化周波数で動く合成部
// Copyright (c) 2026 madscient
// SPDX-License-Identifier: MIT

#include "opk_core.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace openopk
{
	const ChipParams kOpkParams = { 64, 19 };

	namespace
	{
		constexpr double kPi = 3.14159265358979323846;
		constexpr int kRegOffset[8] = { 0x0, 0x1, 0x4, 0x5, 0x8, 0x9, 0xc, 0xd };

		struct Tables
		{
			uint16_t logSin[256];   // 1/4 周期。256 で 6dB
			uint16_t exp[256];

			Tables()
			{
				for (int i = 0; i < 256; i++)
				{
					logSin[i] = static_cast<uint16_t>(std::lround(-std::log2(std::sin((i + 0.5) * kPi / 512)) * 256));
					exp[i] = static_cast<uint16_t>(std::lround(std::exp2((255 - i) / 256.0) * 1024));
				}
			}
		};

		const Tables kTables;

		constexpr int kMultiple[16] = { 1, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 20, 24, 24, 30, 30 };   // 0.5 倍単位

		// 8 回のうち何回進めるか。行は速さの下位 2 ビット
		constexpr uint8_t kEgPattern[4][8] = {
			{ 0, 1, 0, 1, 0, 1, 0, 1 },
			{ 0, 1, 0, 1, 1, 1, 0, 1 },
			{ 0, 1, 1, 1, 0, 1, 1, 1 },
			{ 0, 1, 1, 1, 1, 1, 1, 1 },
		};

		// 毎標本進む速さで、2 倍進む回
		constexpr uint8_t kEgPatternFast[4][8] = {
			{ 0, 0, 0, 0, 0, 0, 0, 0 },
			{ 0, 0, 0, 1, 0, 0, 0, 1 },
			{ 0, 1, 0, 1, 0, 1, 0, 1 },
			{ 0, 1, 1, 1, 0, 1, 1, 1 },
		};

		constexpr int kRhythmGain = 302;    // 1/256 単位。DAC の曲線を掛けないときの、同じ値の FM に対するリズムの大きさ

		// リズムの波形の中の、番号ごとの始まりと終わり。6 と 7 は全体
		constexpr int kRhythmBegin[8] = { 8192, 8592, 10640, 11240, 14088, 0, 0, 0 };
		constexpr int kRhythmEnd[8] = { 8592, 10640, 11240, 14088, 16384, 8192, 16384, 16384 };

		// 進んだ標本の数がこの倍数になるたびに、音量が 1 段ずつ下がる。2 のべき乗に限る。6 と 7 は全長と同じなので、鳴っている間は下がらない
		constexpr int kRhythmDecay[8] = { 128, 512, 128, 512, 512, 1024, 16384, 16384 };
		constexpr int kRhythmDecayMax = 7;      // キーオンの間はここで止まり、キーオフの後はここまで下がると消える
		constexpr int kRhythmRelease = 96;      // キーオフの後の 1 段の長さ（FM の標本数）。4 チャンネル共通の刻みで、キーオフの時刻には揃わない

		// DAC の曲線。[負の側か][範囲][節]。値の大きさが 2 倍になるごとに範囲が替わり、範囲の中では 9 点を結ぶ。
		// 行は範囲の端が 512、1024、2048、4096、8192 のもので、値はその範囲の倍率で割って 4096 の範囲に揃えてある。
		// 9 点は端の 1/2 から 1 まで。最初の行だけは、それより下に範囲の切れ目が無いので、0 から 512 まで。
		// 全体の倍率は、最大の音量の正弦波の基音が、曲線を掛けないときと同じ大きさになるように決めた
		constexpr int kFmDac[2][4][9] = {
			{
				{ 0, 280, 552, 815, 1077, 1360, 1677, 2021, 2437 },
				{ 1234, 1213, 1493, 1471, 1660, 1786, 1978, 2243, 2583 },
				{ 1269, 1410, 1521, 1627, 1783, 1940, 2237, 2512, 2913 },
				{ 1473, 1589, 1718, 1884, 2043, 2258, 2586, 2997, 3584 },
			},
			{
				{ 0, 479, 923, 1360, 1793, 2285, 2815, 3481, 4306 },
				{ 2222, 2197, 2323, 2538, 2742, 3047, 3423, 3905, 4710 },
				{ 2313, 2396, 2502, 2671, 2916, 3262, 3668, 4228, 5174 },
				{ 2581, 2639, 2775, 2974, 3219, 3617, 4132, 4884, 6021 },
			},
		};
		// リズムは、同じ値の FM より大きく出る。その比が値の大きさで変わるので、FM の表に倍率を掛ける形にはできない
		constexpr int kRhythmDac[2][5][9] = {
			{
				{ 0, 348, 686, 1009, 1337, 1688, 2081, 2507, 3022 },
				{ 1511, 1614, 1748, 1902, 2063, 2258, 2517, 2795, 3168 },
				{ 1584, 1705, 1849, 1998, 2174, 2389, 2679, 3019, 3423 },
				{ 1710, 1857, 2008, 2190, 2394, 2631, 2969, 3410, 3943 },
				{ 1973, 2114, 2311, 2520, 2755, 3067, 3549, 4139, 5148 },
			},
			{
				{ 0, 593, 1145, 1688, 2222, 2835, 3491, 4316, 5340 },
				{ 2669, 2790, 2944, 3148, 3418, 3759, 4202, 4793, 5608 },
				{ 2805, 2908, 3070, 3277, 3559, 3935, 4409, 5075, 5986 },
				{ 2994, 3115, 3272, 3499, 3829, 4238, 4798, 5643, 6682 },
				{ 3342, 3456, 3625, 3880, 4248, 4808, 5295, 6440, 7204 },
			},
		};

		template <size_t N>
		int Dac(const int (&table)[2][N][9], int v)
		{
			// 渡された波形の値が、チップの値の範囲を越えていることがある。表の端で止めないと、次の範囲の頭に戻って小さくなる
			v = std::clamp(v, -(512 << (N - 1)), (512 << (N - 1)) - 1);
			const float a = (v < 0 ? ~v : v) + 0.5f;
			int range;
			const float m = std::frexp(a, &range);
			range = std::max(range, 9);
			const int* p = table[v < 0][range - 9];
			const float x = range == 9 ? a / 64 : (m - 0.5f) * 16;
			const int i = static_cast<int>(x);
			const float y = std::ldexp(p[i] + (p[i + 1] - p[i]) * (x - i), range - 12);
			return static_cast<int>(std::lround(v < 0 ? -y : y));
		}

		// 番号の終わりにいるか。ちょうど一致したときだけで、番号が替わって越えた所から鳴り出すと、そのまま先の音まで鳴る
		bool AtRhythmEnd(int number, int count)
		{
			return (kRhythmBegin[number] + count - kRhythmEnd[number]) % Core::kRhythmLength == 0;
		}

		int EgStep(int rate, uint32_t counter)
		{
			if (rate < 4)
				return 0;
			int shift = 12 - (rate >> 2);
			if (shift > 0)
			{
				if (counter & ((1u << shift) - 1))
					return 0;
				return kEgPattern[rate & 3][(counter >> shift) & 7];
			}
			if (shift == 0)
				return kEgPattern[rate & 3][counter & 7];
			if (rate >= 60)
				return 4;
			return (1 << (-shift - 1)) << kEgPatternFast[rate & 3][counter & 7];
		}
	}

	Core::Core(const ChipParams& params) : params_(params)
	{
		Reset();
	}

	void Core::Reset()
	{
		regs_.fill(0);
		ch_ = {};
		rhythm_ = {};
		counter_ = 0;
		for (int ch = 0; ch < kChannels; ch++)
			for (int op = 0; op < 2; op++)
				UpdateOperator(ch, op);
	}

	void Core::Write(unsigned addr, unsigned data)
	{
		addr &= 0xff;
		data &= 0xff;
		const unsigned rise = data & ~regs_[addr];
		regs_[addr] = static_cast<uint8_t>(data);
		if (addr == 0x84)
			for (int ch = 0; ch < kRhythmChannels; ch++)
			{
				Rhythm& r = rhythm_[ch];
				if (rise >> ch & 1)
				{
					r = {};
					r.playing = true;
					r.number = regs_[0x80 + ch] >> 4 & 7;
					r.last = r.value = RhythmSample(r.number, 0);
				}
				r.key = (data >> ch & 1) != 0;
			}
		if (addr >= 0x10 && addr < 0x70)
		{
			int ch = (addr & 1) | ((addr & 0xc) >> 1);
			int op = (addr >> 1) & 1;
			if (addr >= 0x50)
			{
				// 連動のとき、書き込みは両方のオペレータのレジスタに入る。後で連動を切っても、入った値は残る
				if (regs_[0x70 + ch] & 0x80)
					regs_[addr ^ 2] = static_cast<uint8_t>(data);
				UpdatePitch(ch);
			}
			else
				UpdateOperator(ch, op);
			if (addr < 0x20 && op == 1)
			{
				bool key = (data & 0x80) != 0;
				if (key != ch_[ch].key)
				{
					ch_[ch].key = key;
					for (Operator& o : ch_[ch].op)
						o.state = key ? Eg::Damp : Eg::Release;
				}
			}
		}
	}

	void Core::UpdateOperator(int ch, int op)
	{
		Operator& o = ch_[ch].op[op];
		const uint8_t* r = &regs_[0x10 + kRegOffset[ch] + op * 2];
		o.half = (r[0x00] & 0x20) != 0;
		o.vibrato = (r[0x00] & 0x40) != 0;
		o.tl = r[0x10] == 0xff ? kEgMax : r[0x10];     // 0xff だけは刻みから外れて、まったく漏れない
		o.ar = r[0x20] >> 4;
		o.dr = r[0x20] & 15;
		o.sl = r[0x30] >> 4;
		o.sl = (o.sl == 15 ? 31 : o.sl) * 16;
		o.sr = r[0x30] & 15;
		UpdatePitch(ch);
	}

	void Core::UpdatePitch(int ch)
	{
		const int ofs = kRegOffset[ch];
		for (int op = 0; op < 2; op++)
		{
			const int src = ofs + op * 2;
			const int hi = regs_[0x50 + src];
			const int blk = hi >> 5;
			const int fnum = (hi & 31) << 4 | regs_[0x60 + src] >> 4;
			const int ctl = regs_[0x10 + ofs + op * 2];
			Operator& o = ch_[ch].op[op];
			o.fnum = 2 * fnum;
			o.block = static_cast<uint8_t>(blk);
			o.multiple = static_cast<uint8_t>(kMultiple[ctl & 15]);
			const int ks = blk << 1 | fnum >> 8;
			o.rks = static_cast<uint8_t>(ctl & 0x10 ? ks : ks >> 2);
		}
	}

	void Core::ClockEg(Operator& o)
	{
		int r = 0;
		switch (o.state)
		{
		case Eg::Damp:    r = 12; break;
		case Eg::Attack:  r = o.ar; break;
		case Eg::Decay:   r = o.dr; break;
		case Eg::Sustain:
		case Eg::Release: r = o.sr; break;
		}
		const int rate = r ? std::min(63, r * 4 + o.rks) : 0;
		if (o.state == Eg::Attack)
		{
			if (r == 15)
				o.level = 0;
			else if (int step = EgStep(rate, counter_))
				o.level += (~o.level * step) >> 3;
			if (o.level <= 0)
			{
				o.level = 0;
				o.state = Eg::Decay;
			}
			return;
		}
		if (o.state == Eg::Decay && o.level >= o.sl)
		{
			o.state = Eg::Sustain;
			return;
		}
		o.level = std::min(kEgMax, o.level + EgStep(rate, counter_));
	}

	uint32_t Core::Step(const Operator& o) const
	{
		int f = o.fnum;
		if (o.vibrato)
		{
			const int pos = counter_ >> 10 & 7;
			const int depth = (f >> 7) >> (pos & 1);
			if (pos & 3)
				f += pos & 4 ? -depth : depth;
		}
		return static_cast<uint32_t>((f << o.block >> 1) * o.multiple) >> 1;
	}

	int Core::Output(const Operator& o, int modulation) const
	{
		const int p = (static_cast<int>(o.phase >> (params_.phaseBits - 10)) + modulation) & 1023;
		if (o.half && (p & 512))
			return 0;
		const int quarter = p & 256 ? 255 - (p & 255) : p & 255;
		const int att = o.level + o.tl;
		if (att >= kEgMax)
			return 0;
		const int log = kTables.logSin[quarter] + att * 8;
		const int v = kTables.exp[log & 255] * 2 >> (log >> 8);
		return p & 512 ? ~v : v;       // 負の側は 1 の補数。強いフィードバックはこの 1 の差で別の波形になる
	}

	int Core::RhythmSample(int number, int count) const
	{
		const size_t pos = (kRhythmBegin[number] + count) % kRhythmLength;
		return pos < wave_.size() ? wave_[pos] : 0;
	}

	// 段は、count の 1 つのビットが落ちるたびに進む。番号が替わって見るビットが替わり、それで落ちたときも 1 段進む
	void Core::StepRhythmDecay(Rhythm& r)
	{
		const bool tap = (r.count & kRhythmDecay[r.number] / 2) != 0;
		if (r.key && r.tap && !tap && r.decay < kRhythmDecayMax)
			r.decay++;
		r.tap = tap;
	}

	void Core::StepRhythm(Rhythm& r)
	{
		r.count++;
		StepRhythmDecay(r);
		if (AtRhythmEnd(r.number, r.count))
		{
			r.playing = false;
			r.count %= kRhythmLength;
			return;
		}
		r.last = r.value;
		r.value = RhythmSample(r.number, r.count);
	}

	int Core::ClockRhythm(int ch)
	{
		Rhythm& r = rhythm_[ch];
		const int ctl = regs_[0x80 + ch];
		const int number = ctl >> 4 & 7;
		const bool slow = (ctl & 0x80) != 0;
		if (number != r.number)
		{
			r.number = number;
			// 鳴っている途中で番号が変わると、標本が 1 つ余分に進む
			if (r.playing)
				r.count++;
			// 鳴り終わったチャンネルも、キーオンのまま番号が変わると、続きの位置から鳴り出す。終わりが同じ 6 と 7 の間では鳴らない
			r.playing |= r.key && !AtRhythmEnd(number, r.count);
			StepRhythmDecay(r);
			r.last = r.value = RhythmSample(number, r.count);
		}
		if (r.playing && !r.key && counter_ % kRhythmRelease == 0 && ++r.decay >= kRhythmDecayMax)
			r.playing = false;
		if (!r.playing)
			return 0;
		// 標本は 3 回ごとに替わる。遅い方は 6 回で、前の半分には 1 つ前との平均が出る
		const int v = slow && r.phase < 3 ? (r.last + r.value) >> 1 : r.value;
		const int vol = (ctl & 15) + r.decay;
		r.phase += slow ? 1 : 2;
		if (r.phase >= 6)
		{
			r.phase -= 6;
			StepRhythm(r);
		}
		if (!(regs_[0x01] & 1))
			return 0;
		const auto level = [vol](int x) { return (vol & 1 ? x * 3 >> 2 : x) >> (vol >> 1); };
		// チップの波形は、どの番号も 0 から始まる。録音から作った波形ではそこが 0 からずれるので、始まりの標本を引いて、鳴り始めの段差を防ぐ
		const int begin = RhythmSample(number, 0);
		return dacCurve_ ? Dac(kRhythmDac, level(v)) - Dac(kRhythmDac, level(begin)) : level(v - begin) * kRhythmGain / 256;
	}

	void Core::Clock(int32_t& left, int32_t& right)
	{
		left = right = 0;
		counter_++;
		for (int ch = 0; ch < kChannels; ch++)
		{
			Channel& c = ch_[ch];
			const int ctl = regs_[0x70 + ch];
			// 鳴っている途中のキーオンは、キャリアが消えるまで絞ってから、2 つのオペレータを同時に始める
			if (c.op[1].state == Eg::Damp && c.op[1].level >= kEgMax)
				for (Operator& o : c.op)
				{
					o.state = Eg::Attack;
					o.phase = 0;
				}
			for (Operator& o : c.op)
			{
				ClockEg(o);
				o.phase = (o.phase + Step(o)) & ((1u << params_.phaseBits) - 1);
			}
			const int fb = ctl & 7;
			const int self = fb ? (c.feedback[0] + c.feedback[1]) >> (9 - fb) : 0;
			// キャリアを変調するのは、1 標本前のモジュレータの出力
			int out = Output(c.op[1], c.feedback[0]);
			c.feedback[1] = c.feedback[0];
			c.feedback[0] = Output(c.op[0], self);
			if (mask_ >> ch & 1)
				continue;
			if (dacCurve_)
				out = Dac(kFmDac, out);
			if (ctl & 0x20)
				left += out;
			if (ctl & 0x40)
				right += out;
		}
		for (int ch = 0; ch < kRhythmChannels; ch++)
		{
			const int out = ClockRhythm(ch);
			if (mask_ >> (kChannels + ch) & 1)
				continue;
			left += out;
			right += out;
		}
	}
}
