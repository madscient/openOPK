// チップの振る舞いの試験。期待値は、YM7129 の録音で測った値か、録音と照合した別の実装の値で、エンジンの式からは作らない。
// 測った値の出所は docs/registers.md。失敗は終了コードと標準エラーで知らせ、窓は出さない。

#include "opk.h"
#include "wave_file.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace
{
	int failures = 0;

	void Near(double got, double want, double tolerance, const char* what)
	{
		if (std::fabs(got - want) <= tolerance)
			return;
		std::fprintf(stderr, "NG: %s: %.4f（期待 %.4f ± %.4f）\n", what, got, want, tolerance);
		failures++;
	}

	constexpr int kRate = 55930;            // クロックの 1/64 に揃え、標本化周波数の変換を通さない
	constexpr unsigned kClock = kRate * 64;

	struct Chip
	{
		FM::OPK2 opk;

		Chip()
		{
			opk.Init(kClock, kRate);
			Set({ { 0x20, 0xff }, { 0x30, 0xf0 }, { 0x40, 0x00 }, { 0x10, 0x01 },      // モジュレータは絞りきる
				{ 0x22, 0x00 }, { 0x32, 0xf0 }, { 0x42, 0x00 }, { 0x12, 0x01 },
				{ 0x70, 0xe0 } });
			Pitch(4, 320);
		}

		void Set(std::initializer_list<std::pair<unsigned, unsigned>> regs)
		{
			for (const auto& r : regs)
				opk.SetReg(r.first, r.second);
		}

		void Pitch(int blk, int fnum) { Set({ { 0x52u, static_cast<unsigned>(blk << 5 | fnum >> 4) }, { 0x62u, static_cast<unsigned>(fnum & 15) << 4 } }); }

		void Rhythm(const std::vector<int16_t>& wave)
		{
			if (!opk.LoadRhythmSample(WaveFile(wave).path.c_str()))
			{
				std::fprintf(stderr, "NG: リズムの波形が読めない\n");
				failures++;
			}
			opk.SetReg(0x01, 0xff);
		}

		std::vector<int> Run(int count, int side = 0)
		{
			std::vector<FM::Sample> v(static_cast<size_t>(count) * 2, 0);
			opk.Mix(v.data(), count);
			std::vector<int> r(count);
			for (int i = 0; i < count; i++)
				r[i] = v[i * 2 + side];
			return r;
		}
	};

	int Span(const std::vector<int>& v)
	{
		return *std::max_element(v.begin(), v.end()) - *std::min_element(v.begin(), v.end());
	}

	// 上向きに 0 を横切る点の、最初と最後の間隔から周波数を求める
	double Hz(const std::vector<int>& v)
	{
		double first = -1, last = -1;
		int count = 0;
		for (size_t i = 1; i < v.size(); i++)
			if (v[i - 1] < 0 && v[i] >= 0)
			{
				last = i - static_cast<double>(v[i]) / (v[i] - v[i - 1]);
				if (first < 0)
					first = last;
				else
					count++;
			}
		return count ? count * static_cast<double>(kRate) / (last - first) : 0;
	}

	double Db(const std::vector<int>& v, double fromSec, double toSec)
	{
		double sum = 0;
		const int a = static_cast<int>(fromSec * kRate), b = static_cast<int>(toSec * kRate);
		for (int i = a; i < b; i++)
			sum += static_cast<double>(v[i]) * v[i];
		return 10 * std::log10(sum / (b - a) + 1e-9);
	}

	double Tone(int blk, int fnum, int mul)
	{
		Chip c;
		c.Pitch(blk, fnum);
		c.Set({ { 0x12, 0x80u | mul } });
		return Hz(c.Run(kRate));
	}

	// -3dB から -33dB まで下がる速さ (dB/秒)
	double Decay(int blk, int dr, int scale)
	{
		Chip c;
		c.Pitch(blk, 320);
		c.Set({ { 0x32, 0xf0u | dr }, { 0x42, 0xf0 }, { 0x12, 0x81u | scale << 4 } });
		const auto v = c.Run(kRate * 2);
		const int n = blk < 6 ? 105 * 2 : 105;      // 音の 1〜2 周期
		double t3 = 0, t33 = 0, top = 0;
		for (int i = 0; i + n < static_cast<int>(v.size()); i += n)
		{
			const double e = Db(v, static_cast<double>(i) / kRate, static_cast<double>(i + n) / kRate);
			if (i == 0)
				top = e;
			if (!t3 && e < top - 3)
				t3 = i;
			if (!t33 && e < top - 33)
				t33 = i;
		}
		return -30.0 * kRate / (t33 - t3);
	}

	void Chaos(int fb, const int (&want)[24])
	{
		Chip c;
		c.Set({ { 0x20, 0x10 }, { 0x22, 0x10 }, { 0x70, 0xe0u | fb }, { 0x12, 0x81 } });
		const auto v = c.Run(2688);
		if (!std::equal(std::begin(want), std::end(want), v.end() - 24))
		{
			std::fprintf(stderr, "NG: 強いフィードバックの波形（FB = %d）\n", fb);
			failures++;
		}
	}

	constexpr int kRhythmLength = 16384;
	constexpr double kRhythmGain = 1.18;    // 同じ値の FM に対する大きさ。DAC の歪みを掛けた 2 つの曲線の比を、波形の全体で均した値

	struct { int begin, length, interval; } const kRhythm[8] = {
		{ 8192, 400, 128 }, { 8592, 2048, 512 }, { 10640, 600, 128 }, { 11240, 2848, 512 },
		{ 14088, 2296, 512 }, { 0, 8192, 1024 }, { 0, 16384, kRhythmLength }, { 0, 16384, kRhythmLength } };

	double Level(int steps)
	{
		return std::pow(0.5, steps / 2) * (steps & 1 ? 0.75 : 1.0);
	}

	std::vector<int16_t> Noise()
	{
		std::vector<int16_t> w(kRhythmLength);
		uint32_t s = 1;
		for (int16_t& x : w)
			x = static_cast<int16_t>(static_cast<int>((s = s * 1664525 + 1013904223) >> 16) % 16001 - 8000);
		return w;
	}

	// 番号 n で、キーオンから from 番目以降の標本が、steps 段下がった所から鳴る形。標本の位置は波形の終わりで頭に回り、段は 7 で頭打ちになる
	std::vector<double> Play(const std::vector<int16_t>& w, int n, int from, int count, int steps = 0)
	{
		std::vector<double> r;
		for (int k = from; k < from + count; k++)
			r.push_back((w[(kRhythm[n].begin + k) % kRhythmLength] - w[kRhythm[n].begin]) * Level(std::min(7, steps + k / kRhythm[n].interval - from / kRhythm[n].interval)));
		return r;
	}

	// 出力は 3 標本ごとに替わる。替わり目がどこに来るかは測っていないので、いちばん合う所で比べる。NaN の所は比べない
	void Same(const std::vector<int>& v, const std::vector<double>& want, const char* what)
	{
		double best = 1e9;
		for (size_t shift = 0; shift < 6; shift++)
		{
			double worst = 0;
			for (size_t i = 0; i < want.size() * 3 && i + shift < v.size(); i++)
				if (!std::isnan(want[i / 3]))
					worst = std::max(worst, std::fabs(v[i + shift] - want[i / 3] * kRhythmGain));
			best = std::min(best, worst);
		}
		Near(best, 0, 20, what);
	}

	void ReleaseTest();

	void RhythmTest()
	{
		const auto w = Noise();
		for (unsigned n = 0; n < 8; n++)
		{
			const int length = kRhythm[n].length;
			char what[80];
			auto want = Play(w, n, 0, length);
			want.resize(length + 60, 0);
			Chip c;
			c.Rhythm(w);
			c.Set({ { 0x80, n << 4 }, { 0x84, 1 } });
			std::snprintf(what, sizeof what, "リズムの番号 %u（速い方）", n);
			Same(c.Run(length * 3 + 180), want, what);

			std::vector<double> half;
			for (int k = 0; k < length + 60; k++)
			{
				// 段が変わる所の平均に、どちらの段が掛かるかは測っていない
				half.push_back(k == length || (k && k < length && k % kRhythm[n].interval == 0) ? NAN : ((k ? want[k - 1] : 0) + want[k]) / 2);
				half.push_back(want[k]);
			}
			Chip d;
			d.Rhythm(w);
			d.Set({ { 0x80, 0x80 | n << 4 }, { 0x84, 1 } });
			std::snprintf(what, sizeof what, "リズムの番号 %u（遅い方）", n);
			Same(d.Run(length * 6 + 360), half, what);
		}
		for (unsigned volume = 0; volume < 6; volume++)
		{
			Chip c;
			c.Rhythm(w);
			c.Set({ { 0x83, 0x50 | volume }, { 0x84, 8 } });
			Same(c.Run(3000), Play(w, 5, 0, 990, volume), "リズムの音量は 2 段で半分、奇数の段は 0.75 倍");
		}
		{
			Chip c;
			c.Rhythm(w);
			c.Set({ { 0x01, 0xfe }, { 0x80, 0x50 }, { 0x84, 1 } });
			const auto off = c.Run(900);
			Near(Span(off), 0, 0, "$01 の bit0 が 0 なら、リズムは鳴らない");
			c.Set({ { 0x01, 0xff } });
			Same(c.Run(900), Play(w, 5, 300, 290), "$01 の bit0 が 0 の間も、リズムの位置は進む");
		}
		{
			Chip c;
			c.Rhythm(w);
			c.Set({ { 0x80, 0x10 }, { 0x84, 1 } });
			c.Run(1800);
			c.Set({ { 0x80, 0x30 } });
			const auto v = c.Run(1800);
			Same(v, Play(w, 3, 601, 590, 1), "鳴っている途中で番号を替えると、位置と段を引き継ぐ");
			Chip d;     // 同じ時刻に番号 3 で鳴らし始めた音
			d.Rhythm(w);
			d.Set({ { 0x80, 0x30 }, { 0x84, 1 } });
			d.Run(1800 + 3);
			Near(v == d.Run(1800), 1, 0, "鳴っている途中で番号を替えると、位置が 1 標本進む");
		}
		// 鳴り終わった後、キーオンのまま番号を替えると、続きの位置から鳴る。段の数は録音の大きさから求めた値
		const struct { unsigned before, after; int position, steps; } resume[] = {
			{ 0, 1, 400, 3 }, { 1, 2, 2048, 4 }, { 2, 3, 600, 5 }, { 3, 4, 2848, 5 }, { 4, 5, 2296, 4 }, { 7, 0, 0, 1 } };
		for (const auto& r : resume)
		{
			Chip c;
			c.Rhythm(w);
			c.Set({ { 0x80, r.before << 4 }, { 0x84, 1 } });
			c.Run(kRhythm[r.before].length * 3 + 300);
			c.Set({ { 0x80, r.after << 4 } });
			char what[80];
			std::snprintf(what, sizeof what, "番号 %u が鳴り終わった後で %u に替える", r.before, r.after);
			Same(c.Run(400), Play(w, static_cast<int>(r.after), r.position, 120, r.steps), what);
		}
		{
			Chip c;
			c.Rhythm(w);
			c.Set({ { 0x80, 0x60 }, { 0x84, 1 } });
			c.Run(kRhythmLength * 3 + 300);
			c.Set({ { 0x80, 0x70 } });
			const auto v = c.Run(900);
			Near(*std::max_element(v.begin(), v.end()) - *std::min_element(v.begin(), v.end()), 0, 0, "番号 6 が鳴り終わった後で 7 に替えても鳴らない");
		}
		{
			// 番号 3 の終わりは 4 の終わりとずれているので、4 に替えると波形を一周するまで鳴る。録音では約 850ms で止まった
			Chip c;
			c.Rhythm(w);
			c.Set({ { 0x80, 0x30 }, { 0x84, 1 } });
			c.Run(2848 * 3 + 300);
			c.Set({ { 0x80, 0x40 } });
			const auto v = c.Run(kRate);
			Same(v, Play(w, 4, 2848, 15000, 5), "終わりを越えた所から鳴り出した音は、7 段で頭打ちになって鳴り続ける");
			int last = 0;
			for (int i = 0; i < static_cast<int>(v.size()); i++)
				last = v[i] ? i : last;
			Near(last * 1000.0 / kRate, 850, 3, "終わりを越えた所から鳴り出した音が止まる時刻 (ms)");
		}
		ReleaseTest();
	}

	// キーオフの後の段。速さ、離した時刻、音量によらず、流れ続ける 1 つの刻みで進み、それまでに下がった段を含めて 7 段で消える
	void ReleaseTest()
	{
		std::vector<int16_t> flat(kRhythmLength, 10000);
		flat[0] = 0;
		const struct { unsigned reg; int length, volume, dropped; } cases[] = {
			{ 0xe0, 3000, 0, 0 }, { 0xe0, 3037, 0, 0 }, { 0x60, 3000, 0, 0 }, { 0xe3, 3000, 3, 0 }, { 0x50, 7000, 0, 2 } };
		int phase = -1;
		for (const auto& t : cases)
		{
			Chip c;
			c.Rhythm(flat);
			c.Set({ { 0x80, t.reg }, { 0x84, 1 } });
			c.Run(t.length);
			c.Set({ { 0x84, 0 } });
			const auto v = c.Run(3000);
			std::vector<int> at;
			for (int i = 1; i < static_cast<int>(v.size()); i++)
				if (v[i] != v[i - 1])
					at.push_back(i);
			char what[100];
			const auto name = [&](const char* s) { std::snprintf(what, sizeof what, "リズムのキーオフ（$80 = %02X、%d 標本目）：%s", t.reg, t.length, s); return what; };
			Near(static_cast<double>(at.size()), 7 - t.dropped, 0, name("消えるまでの段の数"));
			for (size_t i = 0; i < at.size(); i++)
			{
				Near(v[at[i] - 1] / (10000 * kRhythmGain), Level(t.volume + t.dropped + static_cast<int>(i)), 0.01, name("段の大きさ"));
				if (i)
					Near((at[i] - at[i - 1]) * 1000.0 / kRate, 1.716, 0.03, name("段の間隔 (ms)"));
			}
			Near(v.back(), 0, 0, name("最後は無音"));
			if (at.empty())
				continue;
			const int now = (t.length + at[0]) % 96;
			phase = phase < 0 ? now : phase;
			Near(now, phase, 0, name("刻みの位相"));
		}
	}

	struct Harmonics
	{
		double level;       // 基音の大きさ
		double h[4];        // 基音を sin として、cos 2、sin 3、cos 4、sin 5 の、基音に対する大きさ
	};

	// 見る長さは 50 周ぶん
	Harmonics Measure(Chip& c, double period = 102.4)
	{
		const int count = static_cast<int>(period * 50);
		c.Run(100);
		const auto v = c.Run(count);
		std::complex<double> x[6];
		for (int n = 1; n < 6; n++)
			for (int i = 0; i < count; i++)
				x[n] += static_cast<double>(v[i]) * std::polar(2.0 / count, -2 * 3.14159265358979 * n * i / period);
		Harmonics r{ std::abs(x[1]), {} };
		const double phase = std::arg(x[1]) + 3.14159265358979 / 2;
		for (int n = 2; n < 6; n++)
		{
			const auto y = x[n] * std::polar(1 / r.level, -phase * n);
			r.h[n - 2] = n & 1 ? -y.imag() : y.real();
		}
		return r;
	}

	void NearHarmonics(const Harmonics& got, double base, double db, const double (&h)[4], double dbTolerance, double tolerance, const char* name)
	{
		char what[160];
		std::snprintf(what, sizeof what, "%s の大きさ (dB)", name);
		Near(20 * std::log10(got.level / base), db, dbTolerance, what);
		for (int i = 0; i < 4; i++)
		{
			std::snprintf(what, sizeof what, "%s の %d 倍音", name, i + 2);
			Near(got.h[i], h[i], tolerance, what);
		}
	}

	// 期待値は、正弦波の録音の基音と倍音を直接測った値。録音の極性は返してある。
	// 曲線は全部の音量に共通の 1 つの表で近似しているので、録音との差が 0.11dB、0.008 まで残る。許容はそれに合わせてある
	void CurveTest()
	{
		Chip plain;
		plain.Set({ { 0x12, 0x81 } });
		const Harmonics base = Measure(plain);
		Near(base.h[0], 0, 0.001, "標準では、DAC の歪みは掛からない");

		const struct { unsigned volume; double db, h[4]; } want[] = {
			{ 0, 0, { 0.1196, -0.1048, -0.0065, 0.0482 } }, { 16, -4.27, { 0.0964, -0.0093, 0.0345, -0.0372 } },
			{ 32, -7.28, { 0.1255, -0.0789, -0.0043, 0.0426 } }, { 48, -11.22, { 0.1008, 0.0020, 0.0353, -0.0304 } },
			{ 64, -14.12, { 0.1270, -0.0602, -0.0011, 0.0386 } }, { 80, -17.82, { 0.1030, 0.0096, 0.0354, -0.0256 } } };
		for (const auto& t : want)
		{
			Chip c;
			c.opk.SetDACCurve(true);
			c.Set({ { 0x22, t.volume }, { 0x12, 0x81 } });
			char name[80];
			std::snprintf(name, sizeof name, "DAC の歪みを掛けた正弦波、TL %u", t.volume);
			NearHarmonics(Measure(c), base.level, t.db, t.h, 0.12, 0.009, name);
		}

		// 期待値は 110Hz の正弦波の録音から
		const auto test = [&](unsigned value, unsigned volume, double db, const double (&h)[4], double dbTolerance, double tolerance, unsigned side = 0xe0) {
			Chip c;
			c.opk.SetDACCurve(true);
			c.Pitch(2, 320);
			c.Set({ { 0x50, 0x54 }, { 0x60, 0x00 }, { 0x22, volume }, { 0x70, side }, { 0x00, value }, { 0x12, 0x81 } });
			char name[80];
			std::snprintf(name, sizeof name, "$00 = %02X、TL %u の正弦波", value, volume);
			NearHarmonics(Measure(c, 409.6), base.level, db, h, dbTolerance, tolerance, name);
		};
		test(0x00, 0x20, -4.70, { 0.088, -0.067, 0.004, 0.027 }, 0.12, 0.015, 0xa0);
		test(0x01, 0xff, -12.70, { 0.069, -1.179, -0.093, 1.390 }, 0.2, 0.05);
		test(0x01, 0x00, -12.70, { 0.069, -1.179, -0.093, 1.390 }, 0.2, 0.05);
		test(0x01, 0x20, -10.64, { 0.032, -1.181, -0.050, 1.398 }, 0.2, 0.05, 0xa0);
		test(0x08, 0x00, -1.06, { -0.009, -0.069, -0.052, 0.167 }, 0.25, 0.02);
		test(0x08, 0x20, -6.73, { -0.128, 0.450, 0.040, 0.176 }, 0.25, 0.02);
		test(0x08, 0x40, -5.15, { 0.057, 0.038, -0.081, 0.237 }, 0.25, 0.02);
		test(0x08, 0x80, -5.76, { 0.145, -0.108, -0.002, 0.020 }, 0.25, 0.02);
		test(0x08, 0x20, -3.86, { -0.125, 0.450, 0.029, 0.164 }, 0.25, 0.02, 0xa0);

		const auto play = [](bool first, bool second) {
			Chip c;
			c.opk.SetDACCurve(true);
			c.Set({ { 0x21, 0xff }, { 0x11, 0x01 }, { 0x33, 0xf0 }, { 0x43, 0x00 }, { 0x23, 0x04 }, { 0x71, 0xe0 }, { 0x53, 0x9a }, { 0x63, 0x50 },
				{ 0x12, first ? 0x81u : 0x01u }, { 0x13, second ? 0x81u : 0x01u } });
			return c.Run(2000);
		};
		const auto a = play(true, false), b = play(false, true), both = play(true, true);
		double worst = 0;
		for (size_t i = 0; i < both.size(); i++)
			worst = std::max(worst, std::fabs(static_cast<double>(both[i]) - a[i] - b[i]));
		Near(worst, 0, 0, "DAC の歪みは、足す前のチャンネルごとに掛かる");

		// 期待値は、ROM の値の 1 LSB（64）ごとの出力の高さを、番号 6 の録音で測った値。±96 は、標本の間に出る平均の値から求めた
		const struct { int lsb; double height, tolerance; } steps[] = {
			{ -96, -8497, 0.02 }, { -48, -3830, 0.01 }, { -27, -2081, 0.01 }, { -21, -1585, 0.01 }, { -13, -939, 0.01 }, { -5, -354, 0.01 },
			{ 5, 211, 0.01 }, { 13, 564, 0.01 }, { 21, 963, 0.01 }, { 27, 1264, 0.01 }, { 48, 2394, 0.01 }, { 96, 5510, 0.02 } };
		const auto hit = [](int begin, int then, unsigned volume = 0) {
			std::vector<int16_t> wave(kRhythmLength, static_cast<int16_t>(then * 64));
			std::fill(wave.begin(), wave.begin() + 50, static_cast<int16_t>(begin * 64));
			Chip c;
			c.Rhythm(wave);
			c.opk.SetDACCurve(true);
			c.Set({ { 0x80, 0x60 | volume }, { 0x84, 1 } });
			return c.Run(300);
		};
		for (const auto& s : steps)
		{
			char what[80];
			std::snprintf(what, sizeof what, "リズムに掛かる DAC の歪み、%d LSB", s.lsb);
			Near(hit(0, s.lsb).back(), s.height, std::fabs(s.height) * s.tolerance + 1, what);
		}
		Near(hit(0, 200).back(), hit(0, 127).back(), 300, "8 ビットの範囲を越えた波形の値は、DAC の端で止まる（正の側）");
		Near(hit(0, -200).back(), hit(0, -128).back(), 1, "8 ビットの範囲を越えた波形の値は、DAC の端で止まる（負の側）");
		Near(hit(0, 42, 2).back(), 963, 11, "リズムに掛かる DAC の歪みは、音量を掛けた後の値で決まる");
		{
			// FM の小さい音の曲線は、単独では測っていない。1 LSB ごとの高さを測ったリズムと同じ曲線で、値が 2 倍の細かさ、大きさが 2.65 倍
			std::vector<int16_t> sine(kRhythmLength);
			for (int i = 0; i < kRhythmLength; i++)
				sine[i] = static_cast<int16_t>(std::lround(1021 * std::sin(i * 3.14159265358979 / 64)));
			Chip fm, rhythm;
			fm.opk.SetDACCurve(true);
			fm.Set({ { 0x22, 96 }, { 0x12, 0x81 } });
			rhythm.Rhythm(sine);
			rhythm.opk.SetDACCurve(true);
			rhythm.Set({ { 0x80, 0x60 }, { 0x84, 1 } });
			Harmonics same = Measure(rhythm, 384);
			same.h[0] += 4 / (3 * 3.14159265358979) * (2.68 / 2.61 - 1) / 2;     // 大きさの比は、正の側が 2.68、負の側が 2.61。その差が 2 倍音に出る
			NearHarmonics(Measure(fm), same.level, -8.46, same.h, 0.1, 0.004, "DAC の歪みを掛けた正弦波、TL 96 を、2 倍の値のリズムと比べたとき");
		}
		const auto r = hit(-27, 27);
		Near(*std::max_element(r.begin(), r.begin() + 140) - *std::min_element(r.begin(), r.begin() + 140), 0, 0, "DAC の歪みを掛けても、リズムは 0 から始まる");
		Near(r.back(), 1264 + 2081, 34, "波形の始まりが 0 でないときは、始まりと今の値を別々に曲線に通した差が出る");
	}

	// $01 の bit1・2・4・5 と、番地の写し
	void SideTest()
	{
		std::vector<int16_t> flat(kRhythmLength, 5000);
		flat[0] = 0;
		const auto height = [&](unsigned value, int side) {
			Chip c;
			c.Rhythm(flat);
			c.Set({ { 0x01, value }, { 0x80, 0x60 }, { 0x84, 1 } });
			return static_cast<double>(c.Run(300, side).back());
		};
		const double base = height(0xff, 0);
		const struct { unsigned value; double left, right; } want[] = {
			{ 0xff, 1.000, 1.036 }, { 0x3f, 1.000, 1.036 }, { 0x01, 1.233, 0.007 }, { 0xc9, 1.233, 0.007 }, { 0x07, 1.299, 0.020 },
			{ 0x11, 0.927, 0.972 }, { 0x17, 0.983, 0.976 }, { 0x31, 0.928, 1.018 }, { 0xfd, 0.942, 1.020 }, { 0xfb, 0.982, 1.031 }, { 0xef, 1.281, 0.056 } };
		for (const auto& t : want)
		{
			char what[80];
			std::snprintf(what, sizeof what, "$01 = %02X のリズムの左の大きさ", t.value);
			Near(height(t.value, 0) / base, t.left, 0.003, what);
			std::snprintf(what, sizeof what, "$01 = %02X のリズムの右の大きさ", t.value);
			Near(height(t.value, 1) / base, t.right, 0.003, what);
		}

		const auto tone = [](unsigned value, unsigned mirror, int side) {
			Chip c;
			c.Set({ { 0x01, value }, { mirror, 0xe0 }, { 0x12, 0x81 } });
			return c.Run(1000, side);
		};
		Near(tone(0xff, 0x70, 0) == tone(0x00, 0x70, 0), 1, 0, "$01 は FM の大きさに効かない（左）");
		Near(tone(0xff, 0x70, 1) == tone(0x00, 0x70, 1), 1, 0, "$01 は FM の大きさに効かない（右）");

		Chip c;
		c.Set({ { 0x12, 0x81 }, { 0x78, 0x00 } });
		Near(Span(c.Run(1000)), 0, 0, "$78 は $70 の写し");
		Near(c.opk.GetReg(0x70), 0, 0, "$78 に書いた値は $70 から読める");
		c.Set({ { 0x7f, 0xe3 } });
		Near(c.opk.GetReg(0x77), 0xe3, 0, "$7F は $77 の写し");

		// 左右の片方だけに出すと、両方に出したときより大きい
		Chip both, one;
		both.Set({ { 0x12, 0x81 } });
		one.Set({ { 0x70, 0xc0 }, { 0x12, 0x81 } });
		Near(20 * std::log10(static_cast<double>(Span(one.Run(1000, 1))) / Span(both.Run(1000, 1))), 2.6, 0.05, "片側だけに出した音は 2.6dB 大きい");
		Near(Span(one.Run(1000, 0)), 0, 0, "片側だけに出した音は、反対側に出ない");
	}

	// $00
	void TestRegister()
	{
		{
			Chip c;
			c.Set({ { 0x00, 0x01 }, { 0x70, 0x80 } });
			Near(Span(c.Run(1000)), 0, 0, "$00 の bit0 でも、L/R を切ったチャンネルは鳴らない");
		}
		{
			Chip c;
			c.Set({ { 0x42, 0x0f }, { 0x12, 0x81 } });
			c.Run(100);
			c.Set({ { 0x12, 0x01 } });
			c.Run(2000);
			Near(Span(c.Run(1000)), 0, 0, "RR 15 では、すぐに消える");
			c.Set({ { 0x00, 0x01 } });
			Near(Span(c.Run(1000)) > 8000, 1, 0, "$00 の bit0 で、キーオフの後に消えたオペレータも最大の大きさで鳴る");
		}
		// bit1。速さ 42 までのエンベロープは止まり、46 は 2 標本に 1 段、それより速いものは変わらない
		const auto fall = [](unsigned dr, unsigned value) {
			Chip c;
			c.Set({ { 0x00, value }, { 0x32, 0xf0 | dr }, { 0x42, 0xf0 }, { 0x12, 0x81 } });
			c.Run(20);
			const auto v = c.Run(410);
			return Db(v, 0, 205.0 / kRate) - Db(v, 205.0 / kRate, 410.0 / kRate);
		};
		Near(fall(10, 0), 205 * 0.1875 * 0.1875, 0.6, "DR 10 の速さ");
		Near(fall(10, 2), 0, 0.02, "$00 の bit1 で、DR 10 は止まる");
		Near(fall(5, 2), 0, 0.02, "$00 の bit1 で、DR 5 は止まる");
		Near(fall(11, 2) / fall(11, 0), 1.33, 0.06, "$00 の bit1 で、DR 11 は 1.33 倍の速さになる");
		Near(fall(12, 2) / fall(12, 0), 1, 0.02, "$00 の bit1 で、DR 12 の速さは変わらない");
		for (unsigned ar : { 9u, 15u })
		{
			Chip c;
			c.Set({ { 0x00, 2 }, { 0x32, ar << 4 }, { 0x12, 0x81 } });
			const int during = Span(c.Run(2800));
			c.Set({ { 0x00, 0 } });
			Near(during > 1000, ar == 15, 0, "$00 の bit1 の間のキーオンは、AR 15 なら鳴り、AR 9 では鳴らない");
			Near(Span(c.Run(2800)) > 1000, 1, 0, "$00 の bit1 を戻すと、AR 9 も鳴る");
		}
		{
			Chip c;
			c.Set({ { 0x12, 0x81 } });
			c.Run(1000);
			c.Set({ { 0x00, 4 } });
			c.Run(10);
			Near(Span(c.Run(1000)), 0, 0, "$00 の bit2 の間は、位相が動かない");
			c.Set({ { 0x00, 0 } });
			const auto v = c.Run(80);
			Near(static_cast<double>(std::max_element(v.begin(), v.end()) - v.begin()), 25, 2, "$00 の bit2 を戻すと、位相 0 から続く");
		}
		{
			Chip c;
			c.Set({ { 0x00, 8 } });
			const auto l = c.Run(100), r = c.Run(100, 1);
			Near(l.back(), -31100, 1000, "$00 の bit3 の間は、鳴っていなくても直流が出る");
			Near(l.back() - r.back(), 0, 0, "その直流は左右で同じ");
		}

		// ビブラート。段の並びは 0 から
		const double shape[] = { 0, 5.4, 13.4, 5.4, 0, -5.4, -13.5, -5.4 };
		const auto vibrato = [](Chip& c) {
			std::array<double, 8> r{};
			for (double& x : r)
				x = 1200 * std::log2(Hz(c.Run(1024)) / 2184.8);
			return r;
		};
		const auto start = [](Chip& c) {
			c.Pitch(6, 320);
			c.Set({ { 0x12, 0xc1 } });
			c.Run(3500);
		};
		for (unsigned value : { 0x10u, 0x12u })
		{
			Chip c;
			start(c);
			c.Set({ { 0x00, value } });
			for (double x : vibrato(c))
				Near(x, 0, 0.5, "$00 の bit4 の間は、ビブラートのずれが 0");
			c.Run(777);
			c.Set({ { 0x00, 0 } });
			const auto got = vibrato(c);
			for (int i = 0; i < 8; i++)
				Near(got[i], shape[i], 0.5, "$00 の bit4 を戻すと、ビブラートは 0 から始まる");
		}
		{
			// 位置が 1 標本ごとに進むので、音程の平均は動かず、音の周波数から標本化周波数の 1/8 だけ離れた所に線が出る。
			// 線の大きさは、位相を 10 ビットに丸めるために、立てた時の位相の端数で数 dB 変わる。録音の値はそのうちの 1 回
			double power[2] = {};
			for (int k = 0; k < 16; k++)
			{
				Chip c;
				c.Pitch(7, 324);
				c.Set({ { 0x12, 0xc1 } });
				c.Run(3000 + 137 * k);
				c.Set({ { 0x00, 2 } });
				const auto v = c.Run(4096);
				const auto line = [&](int n) {
					std::complex<double> x;
					for (int i = 0; i < 4096; i++)
						x += static_cast<double>(v[i]) * std::polar(1.0, -2 * 3.14159265358979 * n * i / 1024);
					return std::norm(x);
				};
				power[0] += line(81 + 128) / line(81) / 16;
				power[1] += line(128 - 81) / line(81) / 16;
			}
			Near(10 * std::log10(power[0]), -54.5, 4, "$00 の bit1 の間のビブラートの線（上）");
			Near(10 * std::log10(power[1]), -54.5, 4, "$00 の bit1 の間のビブラートの線（下）");

			// 段の中の位置は、普段どおり進み続ける。替わり目が 1024 標本の倍数に来るので、そこで切ると 1 つの段だけが入る
			Chip d;
			start(d);
			d.Set({ { 0x00, 2 } });
			d.Run(1500);
			d.Set({ { 0x00, 0 } });
			d.Run(5 * 1024 - 5000 + 1024 - 1);
			const auto got = vibrato(d);
			double best = 99;
			for (int s = 0; s < 8; s++)
			{
				double worst = 0;
				for (int i = 0; i < 8; i++)
					worst = std::max(worst, std::fabs(got[i] - shape[(i + s) % 8]));
				best = std::min(best, worst);
			}
			Near(best, 0, 0.5, "$00 の bit1 の間も、ビブラートの段の替わり目は動かない");
		}
	}

	// $00 の bit5
	void TestRhythmRegister()
	{
		const auto w = Noise();
		// キーオンの前に立てたときに読まれる位置。i 番目の標本の、i の下位 8 ビットはそのまま、残りは固定された 3 ビットを飛ばして上に入る。
		// 桁上がりの直後だけは、桁上がりが通った所が 0 で読まれる
		const auto place = [](int i) {
			const auto at = [](int i) { return (i & 255) | (i >> 8 & 3) << 10 | (i >> 8 & 4) << 11 | 0x1300; };
			return i & 255 ? at(i) : at(i - 1) + 1;
		};
		const auto stuck = [&](int n, int from, int count) {
			std::vector<double> r;
			for (int i = from; i < from + count; i++)
				r.push_back((i ? w[(kRhythm[n].begin + place(i % 2048)) % kRhythmLength] : w[kRhythm[n].begin]) - w[kRhythm[n].begin]);
			return r;
		};
		for (int n : { 0, 1, 4, 5 })
		{
			Chip c;
			c.Rhythm(w);
			c.Set({ { 0x00, 0x20 }, { 0x80, static_cast<unsigned>(n) << 4 }, { 0x84, 1 } });
			auto want = stuck(n, 0, 2600);
			want[0] = want[2048] = NAN;      // 一周した所の 1 標本は確かめていない
			Same(c.Run(2600 * 3), want, "$00 の bit5 を立ててからキーオンした音は、位置が飛び、段が下がらず、終わらない");
		}
		{
			Chip c;
			c.Rhythm(w);
			c.Set({ { 0x00, 0x20 }, { 0x80, 0x60 }, { 0x84, 1 } });
			c.Run(2048 * 3 + 100);
			Near(Span(c.Run(3000)), 0, 0, "$00 の bit5 を立ててからキーオンした番号 6 は、一周で止まる");
		}
		{
			Chip c;
			c.Rhythm(w);
			c.Set({ { 0x80, 0x50 }, { 0x84, 1 } });
			c.Run(3300);
			c.Set({ { 0x00, 0x20 } });
			Same(c.Run(9000), [&] {
				auto v = Play(w, 5, 1100, 2900, 1);
				for (int i = 0; i < 2900; i++)
					v[i] = (w[1100 + i] - w[0]) * Level(1);
				return v;
			}(), "鳴っている途中で $00 の bit5 を立てると、位置は普段どおり進み、段だけが止まる");
			c.Set({ { 0x84, 0 } });
			c.Run(96 * 8);
			Near(Span(c.Run(5000)) > 5000, 1, 0, "$00 の bit5 の間は、キーオフしても消えない");
			c.Set({ { 0x00, 0 } });
			c.Run(96 * 7);
			Near(Span(c.Run(3000)), 0, 0, "$00 の bit5 を戻すと、キーオフの後の段が進む");
		}
		{
			Chip c;
			c.Rhythm(w);
			c.Set({ { 0x80, 0x10 }, { 0x84, 1 } });
			c.Run(900);
			c.Set({ { 0x00, 0x20 }, { 0x80, 0x30 } });
			const auto v = c.Run(600);       // 段が変わる手前まで
			Chip d;     // 同じ時刻に番号 3 で鳴らし始めた音
			d.Rhythm(w);
			d.Set({ { 0x80, 0x30 }, { 0x84, 1 } });
			d.Run(900);
			Near(v == d.Run(600), 1, 0, "$00 の bit5 の間は、番号を替えても標本が余分に進まない");
		}
		{
			// リズムの値は、FM の 2 倍の細かさで同じ DAC に入り、2.65 倍の大きさで出る。TL 32 の 2 倍の振れ幅の正弦波は、TL 32 の FM と同じ倍音になる
			std::vector<int16_t> sine(kRhythmLength);
			for (int i = 0; i < kRhythmLength; i++)
				sine[i] = static_cast<int16_t>(std::lround(4085 * std::sin(i * 3.14159265358979 / 64)));
			Chip c, plain;
			plain.Set({ { 0x12, 0x81 } });
			c.Rhythm(sine);
			c.Set({ { 0x00, 0x08 }, { 0x80, 0x60 }, { 0x84, 1 } });
			NearHarmonics(Measure(c, 384), Measure(plain).level, -6.73 + 8.46, { -0.128, 0.450, 0.040, 0.176 }, 0.3, 0.03, "$00 = 08 のリズムの正弦波");
		}
	}
}

int main()
{
	Near(Tone(4, 320, 1), 546.20, 0.1, "BLK 4 F-number 320 の周波数");
	Near(Tone(7, 160, 1), 2184.8, 0.3, "BLK 7 F-number 160 の周波数");
	Near(Tone(2, 320, 0), 68.27, 0.1, "MUL 0 は 0.5 倍");
	Near(Tone(2, 320, 11), 1365.5, 0.3, "MUL 11 は 10 倍");
	Near(Tone(2, 320, 13), 1638.6, 0.3, "MUL 13 は 12 倍");
	Near(Tone(2, 320, 14), 2048.2, 0.3, "MUL 14 は 15 倍");
	Near(Tone(0, 301, 0), 16.002, 0.01, "BLK 0、MUL 0 では、奇数の F-number の端数が切り捨てられる");

	{
		Chip c;
		c.Set({ { 0x50, 0x80 | 200 >> 4 }, { 0x60, (200 & 15) << 4 }, { 0x12, 0x81 } });
		Near(Hz(c.Run(kRate)), 341.4, 0.1, "連動が 1 のとき、$50 への書き込みでキャリアの音程が変わる");
		c.Set({ { 0x70, 0x60 } });
		Near(Hz(c.Run(kRate)), 341.4, 0.1, "連動を切っても、入った値は残る");
		c.Set({ { 0x50, 0x80 | 320 >> 4 }, { 0x60, 0 } });
		Near(Hz(c.Run(kRate)), 341.4, 0.1, "連動が 0 のとき、$50 への書き込みはキャリアに効かない");
	}
	{
		// C は離しても鳴り続け、M は離すと消える音。M が消えた後の波形は、初めから M の無い音と同じ正弦波
		Chip c, sine;
		c.Set({ { 0x20, 0x30 }, { 0x40, 0xfb } });
		for (Chip* p : { &c, &sine })
		{
			p->Set({ { 0x12, 0x81 } });
			p->Run(kRate / 20);
			p->Set({ { 0x12, 0x01 } });
			p->Run(kRate / 20);
		}
		c.Set({ { 0x10, 0x81 } });
		std::vector<int> v = c.Run(kRate / 10);
		const std::vector<int> want = sine.Run(kRate / 10);
		Near(Span(want) > 1000, true, 0, "C は離した後も鳴り続けている");
		for (size_t i = 0; i < v.size(); i++)
			v[i] = std::abs(v[i] - want[i]);
		Near(*std::max_element(v.begin(), v.end()), 0, 0, "M の $1x の bit7 を立てても、M は始まらない");
	}
	// 鳴っている間に $52 と $62 を片方ずつ書く。期待値は YM7129 の録音から読んだ周波数
	for (const unsigned link : { 0x80u, 0x00u })
		for (const bool high : { true, false })
		{
			Chip c;
			c.Set({ { 0x70, link | 0x60 }, { 0x12, 0x81 } });
			c.Run(kRate / 10);
			c.Set({ { high ? 0x52u : 0x62u, high ? 0xacu : 0xf0u } });
			Near(Hz(c.Run(kRate / 2)), high ? 655.44 : 571.80, 0.1, "$5x と $6x は、もう片方を待たずに効く");
			c.Set({ { high ? 0x62u : 0x52u, high ? 0xf0u : 0xacu } });
			Near(Hz(c.Run(kRate / 2)), 706.64, 0.1, "$5x と $6x は、どちらを先に書いても同じ音程になる");
		}
	{
		Chip c;
		c.Set({ { 0x12, 0x81 } });
		const double full = Db(c.Run(kRate / 10), 0.02, 0.1);
		c.Set({ { 0x22, 0x20 } });
		Near(Db(c.Run(kRate / 10), 0.02, 0.1) - full, -6.0, 0.1, "$22 = 0x20 は -6dB");
		c.Set({ { 0x22, 0x80 } });
		Near(Db(c.Run(kRate / 10), 0.02, 0.1) - full, -24.0, 0.1, "$22 = 0x80 は -24dB");
		c.Set({ { 0x22, 0xc0 } });
		const double low = Db(c.Run(kRate / 10), 0.02, 0.1);
		c.Set({ { 0x22, 0xfe } });
		Near(Db(c.Run(kRate / 10), 0.02, 0.1) - low, -10.6, 1.5, "$22 = 0xFE は 0xC0 より 10.6dB 小さい");
		c.Set({ { 0x22, 0xff } });
		const auto off = c.Run(kRate / 10);
		Near(*std::max_element(off.begin() + 200, off.end()) - *std::min_element(off.begin() + 200, off.end()), 0, 0, "$22 = 0xFF は無音");
		for (int sl : { 4, 14, 15 })
		{
			Chip d;
			d.Set({ { 0x32, 0xf9 }, { 0x42, static_cast<unsigned>(sl) << 4 }, { 0x12, 0x81 } });
			const double got = Db(d.Run(kRate / 5), 0.15, 0.2) - full;
			if (sl == 15)
				Near(std::max(got, -65.0), -65.0, 0, "SL = 15 は無音まで下がる");
			else
				Near(got, sl * -3.0, 0.3, "SL は 1 段 3dB");
		}
	}

	// 測った速さは、出力の非線形の影響を除いた値
	Near(Decay(4, 4, 0), -30.63, 0.7, "DR 4 の速さ");
	Near(Decay(4, 7, 0), -246.5, 7.0, "DR 7 の速さ");
	Near(Decay(4, 9, 0), -1004, 50.0, "DR 9 の速さ");
	Near(Decay(6, 7, 0), -285.4, 7.0, "DR 7 の速さ（BLK 6）");
	Near(Decay(4, 7, 1), -855.3, 40.0, "DR 7 の速さ（KSR = 1）");
	Near(Decay(5, 7, 1), -1170, 60.0, "DR 7 の速さ（BLK 5、KSR = 1）");

	{
		// 1 段は 1024 標本で、8 段で 1 周する。F-number 320 の深さは 13.5 cent
		Chip c;
		c.Pitch(6, 320);
		c.Set({ { 0x12, 0xc1 } });
		const auto v = c.Run(8192 * 4);
		std::vector<double> cents;
		for (int i = 0; i < 32; i++)
			cents.push_back(1200 * std::log2(Hz({ v.begin() + i * 1024, v.begin() + (i + 1) * 1024 }) / 2184.8));
		Near(*std::max_element(cents.begin(), cents.end()), 13.4, 0.5, "ビブラートの上の端");
		Near(*std::min_element(cents.begin(), cents.end()), -13.5, 0.5, "ビブラートの下の端");
		double sum = 0;
		for (int i = 0; i < 24; i++)
			sum += std::fabs(cents[i] - cents[i + 8]);
		Near(sum / 24, 0, 0.3, "ビブラートの周期は 8192 標本");
		const size_t top = std::max_element(cents.begin(), cents.begin() + 8) - cents.begin();
		const double shape[] = { 13.4, 5.4, 0, -5.4, -13.5, -5.4, 0, 5.4 };
		for (int i = 0; i < 8; i++)
			Near(cents[top + i], shape[i], 0.5, "ビブラートの段の並び");
	}
	{
		// 0.2 秒鳴らした後、鳴ったまま打ち直す。頭の位相は 0 で、そこから 1/4 周期は 25.6 標本
		Chip c;
		c.Set({ { 0x22, 0x10 }, { 0x32, 0xf5 }, { 0x42, 0x24 }, { 0x12, 0x81 } });
		c.Run(kRate * 3 / 20);
		c.Set({ { 0x12, 0x01 } });
		c.Run(kRate / 20);
		c.Set({ { 0x12, 0x81 } });
		const auto v = c.Run(kRate / 20);
		const int peak = *std::max_element(v.begin(), v.end());
		int from = 400;
		while (from < static_cast<int>(v.size()) && std::abs(v[from]) < peak / 40)
			from++;
		Near(from * 1000.0 / kRate, 10.95, 0.6, "鳴っている途中のキーオンは、消えるまで絞ってから始まる (ms)");
		Near(static_cast<double>(std::max_element(v.begin() + from, v.begin() + from + 80) - v.begin() - from), 25, 4, "打ち直しは位相 0 から");
		c.Set({ { 0x12, 0x81 } });
		Near(Db(c.Run(kRate / 50), 0, 0.02) - Db(v, 0.03, 0.05), 0, 1.5, "KON が 1 のままの書き込みでは打ち直さない");
	}
	{
		// 大きさが半分まで落ちてから、打ち直しで半分に戻るまで。期待値は YM7129 の録音から読んだもの
		const struct { int blk, mul, ksr, tl; double ms; } damp[] = {
			{ 1, 15, 0, 0x00, 17.2 }, { 1, 15, 1, 0x00, 9.9 }, { 4, 15, 0, 0x00, 11.5 }, { 4, 15, 1, 0x00, 3.5 },
			{ 7, 0, 0, 0x00, 9.8 }, { 7, 0, 1, 0x00, 2.2 }, { 4, 15, 0, 0x7f, 11.3 }, { 4, 15, 0, 0x80, 11.4 },
		};
		for (const auto& d : damp)
		{
			const int ctl = d.ksr << 4 | d.mul;
			Chip c;
			c.Set({ { 0x20, 0xff }, { 0x22, d.tl }, { 0x32, 0xf0 }, { 0x42, 0x00 }, { 0x52, d.blk << 5 | 20 }, { 0x62, 0x00 }, { 0x12, 0x80 | ctl } });
			auto v = c.Run(kRate / 20);
			const int half = *std::max_element(v.begin(), v.end()) / 2;
			c.Set({ { 0x12, ctl }, { 0x12, 0x80 | ctl } });
			v = c.Run(kRate / 25);
			int from = 0, widest = 0;
			for (int i = 0; i < static_cast<int>(v.size()); i++)
				if (std::abs(v[i]) > half)
				{
					widest = std::max(widest, i - from);
					from = i;
				}
			Near(widest * 1000.0 / kRate, d.ms, 0.5, "鳴っている途中のキーオンで絞る時間 (ms)");
		}
	}

	{
		// 離している間にモジュレータだけが消え、キャリアは消えない（$42 の下位が 0）。打ち直しの音は、初めて鳴らした音と同じ形になる
		const auto set = [](Chip& c) {
			c.Set({ { 0x20, 0x20 }, { 0x40, 0xf9 }, { 0x42, 0xf0 } });
			c.Pitch(4, 333);
			c.Set({ { 0x50, 4 << 5 | 333 >> 4 }, { 0x60, (333 & 15) << 4 }, { 0x12, 0x81 } });
		};
		Chip a, b;
		set(a);
		const auto want = a.Run(1000);
		set(b);
		b.Run(kRate / 10);
		b.Set({ { 0x12, 0x01 } });
		const auto off = b.Run(kRate / 5);
		Near(Db(off, 0.15, 0.2) - Db(want, 0, 0.017), 0, 3, "RR = 0 では、キーオフの後も鳴り続ける");
		b.Set({ { 0x12, 0x81 } });
		const auto v = b.Run(3000);
		int found = 0;
		for (int i = 1; i < 2000; i++)
			found += std::equal(want.begin(), want.end(), v.begin() + i);
		Near(found, 1, 0, "打ち直しは、キャリアが消えた所で 2 つのオペレータを同時に始める");
	}
	{
		Chip c;
		c.Set({ { 0x32, 0x00 }, { 0x12, 0x81 } });
		const auto v = c.Run(kRate / 2);
		Near(*std::max_element(v.begin(), v.end()) - *std::min_element(v.begin(), v.end()), 0, 0, "AR = 0 では鳴らない");
	}
	RhythmTest();
	CurveTest();
	SideTest();
	TestRegister();
	TestRhythmRegister();

	// キーオンから 2664 標本目以降の 24 標本
	Chaos(6, { -1148, -2867, 1244, -45, -2867, 2842, 1321, 2804, 2812, -2551, -2889, 1672,
		2880, -898, -2851, 97, 1015, 2098, 2880, -116, 2736, -2339, 502, 380 });
	Chaos(7, { 2774, -2181, 2850, 2880, -2585, 1672, -2881, -2531, -1000, -1340, -2517, -2089,
		-848, -2593, 1508, 1853, 1015, 1464, 1672, 1275, -2157, 2842, -2537, -399 });

	std::printf(failures ? "%d failed\n" : "ok\n", failures);
	return failures != 0;
}
