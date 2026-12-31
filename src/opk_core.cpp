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

		// DAC の曲線。値の大きさが 2 倍になるごとに範囲が替わり、範囲の中では 9 点を結ぶ。行は範囲で、下から順に、端が first、その 2 倍……のもの。
		// 9 点は端の 1/2 から 1 まで。最初の行だけは、それより下に範囲の切れ目が無いので、0 から端まで。
		// 節の値は、その範囲の倍率で割って 4096 の範囲に揃えてある
		struct DacTable
		{
			int first;
			int node[2][5][9];         // [負の側か][範囲][節]
		};

		// 全体の倍率は、最大の音量の正弦波の基音が、曲線を掛けないときと同じ大きさになるように決めた
		constexpr DacTable kFmDac = { 256,
			{
				{
					{ 0, 245, 497, 739, 981, 1239, 1531, 1857, 2235 },
					{ 1117, 1206, 1302, 1410, 1534, 1688, 1877, 2096, 2341 },
					{ 1178, 1274, 1377, 1491, 1624, 1791, 1998, 2250, 2525 },
					{ 1269, 1410, 1521, 1627, 1783, 1940, 2237, 2512, 2913 },
					{ 1473, 1589, 1718, 1884, 2043, 2258, 2586, 2997, 3584 },
				},
				{
					{ 0, 467, 898, 1309, 1723, 2184, 2697, 3337, 4099 },
					{ 2028, 2144, 2270, 2424, 2628, 2901, 3259, 3718, 4243 },
					{ 2132, 2240, 2361, 2517, 2734, 3030, 3421, 3925, 4500 },
					{ 2313, 2396, 2502, 2671, 2916, 3262, 3668, 4228, 5174 },
					{ 2581, 2639, 2775, 2974, 3219, 3617, 4132, 4884, 6021 },
				},
			} };
		// リズムの値は、FM の 2 倍の細かさで同じ DAC に入る。大きさの比は、負の側が 2.61 倍、正の側が 2.68 倍
		constexpr DacTable kRhythmDac = { 512,
			{
				{
					{ 0, 330, 666, 989, 1317, 1662, 2056, 2490, 2999 },
					{ 1498, 1617, 1746, 1892, 2058, 2263, 2515, 2813, 3138 },
					{ 1579, 1708, 1846, 2000, 2179, 2401, 2681, 3017, 3385 },
					{ 1708, 1849, 2003, 2179, 2379, 2631, 2966, 3388, 3867 },
					{ 1955, 2116, 2293, 2500, 2739, 3052, 3524, 4165, 4904 },
				},
				{
					{ 0, 610, 1170, 1708, 2248, 2848, 3516, 4351, 5345 },
					{ 2646, 2797, 2959, 3161, 3428, 3781, 4250, 4848, 5532 },
					{ 2780, 2919, 3077, 3284, 3567, 3950, 4462, 5118, 5867 },
					{ 2979, 3115, 3277, 3501, 3814, 4240, 4828, 5613, 6543 },
					{ 3320, 3453, 3627, 3882, 4233, 4727, 5444, 6460, 7684 },
				},
			} };
		// $00 の bit3 を立てたときの、値と出力の対応。範囲ごとに、大きくなる向きと小さくなる向きが入れ替わる
		constexpr DacTable kFoldDac = { 256,
			{
				{
					{ 0, 1136, 3408, 5696, 8144, 11808, 15536, 20080, 25152 },
					{ 11384, 10952, 10360, 9376, 8760, 8328, 7976, 7680, 7368 },
					{ 3804, 3916, 4112, 4444, 4812, 5272, 5896, 6676, 7444 },
					{ 3802, 3462, 3204, 3030, 2912, 2806, 2802, 2888, 3050 },
					{ 1455, 1609, 1782, 1979, 2207, 2495, 2889, 3403, 4039 },
				},
				{
					{ 0, 4416, 9056, 13488, 17936, 23344, 29952, 38640, 49392 },
					{ 19816, 18824, 16928, 14456, 12728, 11120, 10024, 9176, 8592 },
					{ 4068, 4492, 4964, 5580, 6316, 7320, 8540, 10252, 12532 },
					{ 5812, 5088, 4344, 3754, 3316, 2980, 2734, 2540, 2388 },
					{ 1212, 1211, 1403, 1714, 2038, 2412, 2892, 3516, 4285 },
				},
			} };
		constexpr int kFoldOffset = -31100;      // 同じとき、鳴っていなくても出る直流。左右とも
		constexpr int kFoldRhythm[2] = { 686, 668 };     // [負の側か]。同じ対応の、FM に対するリズムの大きさ。1/256 単位

		// 左右の片方だけに出した音は、両方に出したときより大きい。1/256 単位
		constexpr int kOneSide = 346;               // DAC の曲線を掛けないときの、FM の倍率
		constexpr int kRhythmOneSide = 341;         // 同じく、リズムの倍率
		constexpr int kOneSideDac[2][5][9] = {      // DAC の曲線に掛ける倍率。並びは DacTable と同じ
			{
				{ 417, 417, 417, 417, 414, 409, 405, 401, 397 },
				{ 395, 403, 405, 408, 408, 400, 397, 392, 391 },
				{ 389, 392, 394, 397, 399, 393, 392, 386, 384 },
				{ 386, 380, 384, 394, 390, 391, 379, 378, 372 },
				{ 368, 371, 375, 375, 381, 380, 374, 366, 355 },
			},
			{
				{ 335, 335, 338, 345, 347, 346, 343, 338, 331 },
				{ 332, 340, 344, 348, 350, 347, 343, 337, 333 },
				{ 333, 337, 343, 345, 346, 343, 337, 330, 328 },
				{ 321, 329, 338, 344, 343, 338, 336, 328, 311 },
				{ 311, 324, 330, 332, 337, 333, 326, 313, 295 },
			},
		};

		// $01 によるリズムの左右の大きさ。1/1024 単位。並びは bit5、bit4、bit2、bit1 を上から並べた値。
		// bit4 が 0 だと、左だけに出した音になり、右には漏れだけが出る
		constexpr int kRhythmSide[16][2] = {
			{ 948, 5 }, { 990, 5 }, { 956, 14 }, { 998, 15 },
			{ 949, 995 }, { 992, 995 }, { 964, 999 }, { 1007, 999 },
			{ 949, 5 }, { 976, 35 }, { 955, 12 }, { 985, 43 },
			{ 950, 1042 }, { 1006, 1056 }, { 965, 1044 }, { 1024, 1061 },
		};

		// $00
		enum : uint8_t
		{
			kTestLoud = 0x01,          // すべてのオペレータの減衰が 0 になる
			kTestCarry = 0x02,         // カウンタの桁上がりが常に立つ。ビブラートの位置は標本ごとに進み、遅いエンベロープは止まる
			kTestPhase = 0x04,         // すべてのオペレータの位相が 0 のまま
			kTestDac = 0x08,           // DAC の値と出力の対応が変わる
			kTestVibrato = 0x10,       // ビブラートのカウンタが 0 のまま
			kTestRhythm = 0x20,        // リズムの段が止まる。立ててからキーオンした音は、位置が飛び飛びに進む
		};
		constexpr int kTestStuck = 0x1300;     // そのとき、位置のうち 1 のままになるビット。桁上がりはここを素通りする

		// v の範囲の番号と、範囲の中の位置（節の番号。端数あり）
		float DacPosition(int first, int v, int& range)
		{
			const float a = ((v < 0 ? ~v : v) + 0.5f) / first;
			const float m = std::frexp(a, &range);
			if (range <= 0)
				return range = 0, a * 8;
			return (m - 0.5f) * 16;
		}

		int Dac(const DacTable& table, int v, bool oneSide)
		{
			// 渡された波形の値が、チップの値の範囲を越えていることがある。表の端で止めないと、次の範囲の頭に戻って小さくなる
			v = std::clamp(v, -(table.first << 4), (table.first << 4) - 1);
			int range;
			const float x = DacPosition(table.first, v, range);
			const auto between = [x](const int (&p)[9]) {
				const int i = static_cast<int>(x);
				return p[i] + (p[i + 1] - p[i]) * (x - i);
			};
			float y = between(table.node[v < 0][range]) * static_cast<float>(table.first << range) / 4096;
			if (oneSide)
				y *= between(kOneSideDac[v < 0][range]) / 256;
			return static_cast<int>(std::lround(v < 0 ? -y : y));
		}

		// 番号の終わりにいるか。ちょうど一致したときだけで、番号が替わって越えた所から鳴り出すと、そのまま先の音まで鳴る
		bool AtRhythmEnd(int number, int count)
		{
			return (kRhythmBegin[number] + count - kRhythmEnd[number]) % Core::kRhythmLength == 0;
		}

		int EgStep(int rate, uint32_t counter, bool carry)
		{
			if (rate < 4)
				return 0;
			int shift = 12 - (rate >> 2);
			if (shift > 0)
			{
				// 桁上がりが常に立っていると、2 標本ごとの段だけが毎回進み、それより遅い段は来ない
				if (carry)
					return shift == 1 && !(counter & 1);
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
		counter_ = vibrato_ = 0;
		for (int ch = 0; ch < kChannels; ch++)
			for (int op = 0; op < 2; op++)
				UpdateOperator(ch, op);
	}

	void Core::Write(unsigned addr, unsigned data)
	{
		addr = Address(addr);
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
					r.count = regs_[0x00] & kTestRhythm ? kTestStuck : 0;
					r.stuck = r.count != 0;
					r.last = r.value = RhythmSample(r.number, r.count);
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
		const bool carry = (regs_[0x00] & kTestCarry) != 0;
		if (o.state == Eg::Attack)
		{
			if (r == 15)
				o.level = 0;
			else if (int step = EgStep(rate, counter_, carry))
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
		o.level = std::min(kEgMax, o.level + EgStep(rate, counter_, carry));
	}

	uint32_t Core::Step(const Operator& o) const
	{
		int f = o.fnum;
		if (o.vibrato)
		{
			const int pos = vibrato_ >> 10 & 7;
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
		const int att = regs_[0x00] & kTestLoud ? 0 : o.level + o.tl;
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
		if (r.key && r.tap && !tap && r.decay < kRhythmDecayMax && !(regs_[0x00] & kTestRhythm))
			r.decay++;
		r.tap = tap;
	}

	void Core::StepRhythm(Rhythm& r)
	{
		r.stuck &= (regs_[0x00] & kTestRhythm) != 0;
		// 桁上がりの直後の 1 標本だけは、固定したビットが 0 に落ちた位置が読まれる
		if (r.stuck)
			r.count = r.count % kRhythmLength | kTestStuck;
		r.count++;
		StepRhythmDecay(r);
		// 固定したビットのために終わりの位置には止まらないが、一周で終わる番号は、一周した所で止まる
		if (AtRhythmEnd(r.number, r.count) && (!r.stuck || r.count == kRhythmLength))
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
			if (r.playing && !(regs_[0x00] & kTestRhythm))
				r.count++;
			// 鳴り終わったチャンネルも、キーオンのまま番号が変わると、続きの位置から鳴り出す。終わりが同じ 6 と 7 の間では鳴らない
			r.playing |= r.key && !AtRhythmEnd(number, r.count);
			StepRhythmDecay(r);
			r.last = r.value = RhythmSample(number, r.count);
		}
		if (r.playing && !r.key && counter_ % kRhythmRelease == 0 && !(regs_[0x00] & kTestRhythm) && ++r.decay >= kRhythmDecayMax)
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
		const bool oneSide = !(regs_[0x01] & 0x10);
		if (regs_[0x00] & kTestDac)
			return Dac(kFoldDac, level(v) >> 1, oneSide) * kFoldRhythm[v < 0] / 256;
		if (dacCurve_)
			return Dac(kRhythmDac, level(v), oneSide) - Dac(kRhythmDac, level(begin), oneSide);
		return level(v - begin) * kRhythmGain / 256 * (oneSide ? kRhythmOneSide : 256) / 256;
	}

	int Core::FmDac(int v, bool oneSide) const
	{
		if (regs_[0x00] & kTestDac)
			return Dac(kFoldDac, v, oneSide);
		if (dacCurve_)
			return Dac(kFmDac, v, oneSide);
		return oneSide ? v * kOneSide / 256 : v;
	}

	void Core::Clock(int32_t& left, int32_t& right)
	{
		const int test = regs_[0x00];
		left = right = test & kTestDac ? kFoldOffset : 0;
		counter_++;
		if (test & kTestVibrato)
			vibrato_ = 0;
		else if (test & kTestCarry)
			vibrato_ = (vibrato_ & ~1023u) + 1024 + ((vibrato_ + 1) & 1023);
		else
			vibrato_++;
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
				o.phase = test & kTestPhase ? 0 : (o.phase + Step(o)) & ((1u << params_.phaseBits) - 1);
			}
			const int fb = ctl & 7;
			const int self = fb ? (c.feedback[0] + c.feedback[1]) >> (9 - fb) : 0;
			// キャリアを変調するのは、1 標本前のモジュレータの出力
			int out = Output(c.op[1], c.feedback[0]);
			c.feedback[1] = c.feedback[0];
			c.feedback[0] = Output(c.op[0], self);
			if (mask_ >> ch & 1)
				continue;
			const int side = ctl & 0x60;
			out = FmDac(out, side != 0x60);
			if (side & 0x20)
				left += out;
			if (side & 0x40)
				right += out;
		}
		const int* side = kRhythmSide[(regs_[0x01] >> 2 & 12) | (regs_[0x01] >> 1 & 3)];
		for (int ch = 0; ch < kRhythmChannels; ch++)
		{
			const int out = ClockRhythm(ch);
			if (mask_ >> (kChannels + ch) & 1)
				continue;
			left += out * side[0] / 1024;
			right += out * side[1] / 1024;
		}
	}
}
