// チップの振る舞いの試験。期待値は、YM7129 の録音で測った値か、録音と照合した別の実装の値で、エンジンの式からは作らない。
// 測った値の出所は docs/registers.md。失敗は終了コードと標準エラーで知らせ、窓は出さない。

#include "opk.h"
#include "wave_file.h"

#include <algorithm>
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

		std::vector<int> Run(int count)
		{
			std::vector<FM::Sample> v(static_cast<size_t>(count) * 2, 0);
			opk.Mix(v.data(), count);
			std::vector<int> r(count);
			for (int i = 0; i < count; i++)
				r[i] = v[i * 2];
			return r;
		}
	};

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
			Near(*std::max_element(off.begin(), off.end()) - *std::min_element(off.begin(), off.end()), 0, 0, "$01 の bit0 が 0 なら、リズムは鳴らない");
			c.Set({ { 0x01, 0x01 } });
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

	// 1 周は 102.4 標本。50 周ぶんを見る
	Harmonics Measure(Chip& c)
	{
		c.Run(100);
		const auto v = c.Run(5120);
		std::complex<double> x[6];
		for (int n = 1; n < 6; n++)
			for (int i = 0; i < 5120; i++)
				x[n] += static_cast<double>(v[i]) * std::polar(2.0 / 5120, -2 * 3.14159265358979 * n * i / 102.4);
		Harmonics r{ std::abs(x[1]), {} };
		const double phase = std::arg(x[1]) + 3.14159265358979 / 2;
		for (int n = 2; n < 6; n++)
		{
			const auto y = x[n] * std::polar(1 / r.level, -phase * n);
			r.h[n - 2] = n & 1 ? -y.imag() : y.real();
		}
		return r;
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
			{ 32, -7.28, { 0.1255, -0.0789, -0.0043, 0.0426 } }, { 64, -14.12, { 0.1261, -0.0605, -0.0013, 0.0390 } } };
		for (const auto& t : want)
		{
			Chip c;
			c.opk.SetDACCurve(true);
			c.Set({ { 0x22, t.volume }, { 0x12, 0x81 } });
			const Harmonics got = Measure(c);
			char what[80];
			std::snprintf(what, sizeof what, "DAC の歪みを掛けた正弦波の大きさ (dB)、TL %u", t.volume);
			Near(20 * std::log10(got.level / base.level), t.db, 0.12, what);
			for (int i = 0; i < 4; i++)
			{
				std::snprintf(what, sizeof what, "DAC の歪みを掛けた正弦波の %d 倍音、TL %u", i + 2, t.volume);
				Near(got.h[i], t.h[i], 0.009, what);
			}
		}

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

		// 期待値は、ROM の値の 1 LSB（64）ごとの出力の高さを、番号 6 の録音で測った値。±48 より上は、標本の間に出る平均の値から求めた曲線による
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
		const auto r = hit(-27, 27);
		Near(*std::max_element(r.begin(), r.begin() + 140) - *std::min_element(r.begin(), r.begin() + 140), 0, 0, "DAC の歪みを掛けても、リズムは 0 から始まる");
		Near(r.back(), 1264 + 2081, 34, "波形の始まりが 0 でないときは、始まりと今の値を別々に曲線に通した差が出る");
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

	// キーオンから 2664 標本目以降の 24 標本
	Chaos(6, { -1148, -2867, 1244, -45, -2867, 2842, 1321, 2804, 2812, -2551, -2889, 1672,
		2880, -898, -2851, 97, 1015, 2098, 2880, -116, 2736, -2339, 502, 380 });
	Chaos(7, { 2774, -2181, 2850, 2880, -2585, 1672, -2881, -2531, -1000, -1340, -2517, -2089,
		-848, -2593, 1508, 1853, 1015, 1464, 1672, 1275, -2157, 2842, -2537, -399 });

	std::printf(failures ? "%d failed\n" : "ok\n", failures);
	return failures != 0;
}
