// openOPK - fmgen に準じた外側と、標本化周波数の変換
// Copyright (c) 2026 madscient
// SPDX-License-Identifier: MIT

#include "opk.h"
#include "opk_core.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <vector>

namespace FM
{
	namespace
	{
		constexpr double kPi = 3.14159265358979323846;
		constexpr int kPhases = 512;
		constexpr int kHalfWidth = 16;      // 遮断周波数を下げないときの、片側の標本数

		// 窓付き sinc による標本化周波数の変換。周波数が同じなら素通しする
		class Resampler
		{
		public:
			void Setup(double inRate, double outRate)
			{
				step_ = inRate / outRate;
				through_ = std::fabs(step_ - 1.0) < 1e-9;
				const double cutoff = std::min(1.0, 1.0 / step_) * 0.95;
				half_ = static_cast<int>(std::ceil(kHalfWidth / std::min(1.0, 1.0 / step_)));
				taps_.assign(static_cast<size_t>(kPhases + 1) * half_ * 2, 0.0f);
				for (int p = 0; p <= kPhases; p++)
				{
					float* t = &taps_[static_cast<size_t>(p) * half_ * 2];
					double sum = 0;
					for (int i = 0; i < half_ * 2; i++)
					{
						const double x = i - (half_ - 1) - static_cast<double>(p) / kPhases;
						const double s = x == 0 ? cutoff : std::sin(kPi * cutoff * x) / (kPi * x);
						const double w = 0.42 + 0.5 * std::cos(kPi * x / half_) + 0.08 * std::cos(2 * kPi * x / half_);
						t[i] = static_cast<float>(s * std::max(0.0, w));
						sum += t[i];
					}
					for (int i = 0; i < half_ * 2; i++)
						t[i] = static_cast<float>(t[i] / sum);
				}
				history_.assign(static_cast<size_t>(half_) * 4 * 2, 0.0f);
				pos_ = 0;
				frac_ = 0;
			}

			template <class Source>
			void Next(Source&& source, double out[2])
			{
				if (through_)
				{
					int32_t v[2];
					source(v[0], v[1]);
					out[0] = v[0];
					out[1] = v[1];
					return;
				}
				frac_ += step_;
				while (frac_ >= 1.0)
				{
					int32_t v[2];
					source(v[0], v[1]);
					// 同じ値を 2 か所に置き、畳み込みで折り返しの判定を要らなくする
					for (int c = 0; c < 2; c++)
						history_[(pos_ + c * half_ * 2) * 2] = static_cast<float>(v[0]),
						history_[(pos_ + c * half_ * 2) * 2 + 1] = static_cast<float>(v[1]);
					pos_ = (pos_ + 1) % (half_ * 2);
					frac_ -= 1.0;
				}
				const double p = frac_ * kPhases;
				const int i0 = static_cast<int>(p);
				const float mixp = static_cast<float>(p - i0);
				const float* a = &taps_[static_cast<size_t>(i0) * half_ * 2];
				const float* b = a + half_ * 2;
				const float* h = &history_[static_cast<size_t>(pos_) * 2];
				double l = 0, r = 0;
				for (int i = 0; i < half_ * 2; i++)
				{
					const float k = a[i] + (b[i] - a[i]) * mixp;
					l += h[i * 2] * k;
					r += h[i * 2 + 1] * k;
				}
				out[0] = l;
				out[1] = r;
			}

		private:
			double step_ = 1;
			double frac_ = 0;
			bool through_ = true;
			int half_ = kHalfWidth;
			int pos_ = 0;
			std::vector<float> taps_;
			std::vector<float> history_;
		};

		uint32_t Little(const uint8_t* p, int bytes)
		{
			uint32_t v = 0;
			for (int i = 0; i < bytes; i++)
				v |= static_cast<uint32_t>(p[i]) << (i * 8);
			return v;
		}

		// 16 ビットのモノラルのリニア PCM だけを読む。count を超えたぶんは捨てる
		bool ReadWave(const char* path, size_t count, std::vector<int16_t>& out)
		{
			if (!path)
				return false;
			std::ifstream f(path, std::ios::binary);
			uint8_t b[16];
			const auto read = [&](void* p, size_t n) {
				f.read(static_cast<char*>(p), static_cast<std::streamsize>(n));
				return static_cast<size_t>(f.gcount());
			};
			if (read(b, 12) != 12 || std::memcmp(b, "RIFF", 4) || std::memcmp(b + 8, "WAVE", 4))
				return false;
			bool format = false;
			while (read(b, 8) == 8)
			{
				const uint32_t size = Little(b + 4, 4);
				if (!std::memcmp(b, "data", 4))
				{
					std::vector<uint8_t> raw(std::min<size_t>(size, count * 2));
					raw.resize(read(raw.data(), raw.size()) & ~size_t{ 1 });
					if (!format || raw.empty())
						return false;
					out.resize(raw.size() / 2);
					for (size_t i = 0; i < out.size(); i++)
						out[i] = static_cast<int16_t>(Little(&raw[i * 2], 2));
					return true;
				}
				std::streamoff skip = static_cast<std::streamoff>(size) + (size & 1);
				if (!std::memcmp(b, "fmt ", 4))
				{
					if (size < 16 || read(b, 16) != 16)
						return false;
					// 0xfffe は拡張形式。16 ビットなら中身はリニア PCM と見る
					const uint32_t tag = Little(b, 2);
					format = (tag == 1 || tag == 0xfffe) && Little(b + 2, 2) == 1 && Little(b + 14, 2) == 16;
					skip -= 16;
				}
				f.seekg(skip, std::ios::cur);
			}
			return false;
		}

		Sample Saturate(int64_t v)
		{
			return static_cast<Sample>(std::clamp<int64_t>(v, std::numeric_limits<Sample>::min(), std::numeric_limits<Sample>::max()));
		}
	}

	struct OPK::Impl
	{
		openopk::Core core{ openopk::kOpkParams };
		Resampler resampler;
		double gain = 1.0;
	};

	OPK::OPK() : impl_(std::make_unique<Impl>())
	{
	}

	OPK::~OPK() = default;

	bool OPK::Init(unsigned int clock, unsigned int rate, bool ip)
	{
		if (!SetRate(clock, rate, ip))
			return false;
		Reset();
		SetVolume(0);
		SetDACCurve(false);
		SetChannelMask(0);
		return true;
	}

	bool OPK::SetRate(unsigned int clock, unsigned int rate, bool)
	{
		if (clock == 0 || rate == 0)
			return false;
		impl_->resampler.Setup(static_cast<double>(clock) / impl_->core.ClockDivider(), rate);
		return true;
	}

	void OPK::Reset()
	{
		impl_->core.Reset();
	}

	void OPK::SetReg(unsigned int addr, unsigned int data)
	{
		if (addr < 0x100)
			impl_->core.Write(addr, data);
	}

	unsigned int OPK::GetReg(unsigned int addr)
	{
		return addr < 0x100 ? impl_->core.Read(addr) : 0;
	}

	bool OPK::LoadRhythmSample(const char* path)
	{
		std::vector<int16_t> wave;
		if (!ReadWave(path, openopk::Core::kRhythmLength, wave))
			return false;
		impl_->core.SetRhythmWave(std::move(wave));
		return true;
	}

	void OPK::Mix(Sample* dest, int nsamples)
	{
		const auto source = [this](int32_t& l, int32_t& r) { impl_->core.Clock(l, r); };
		for (int i = 0; i < nsamples; i++)
		{
			double v[2];
			impl_->resampler.Next(source, v);
			dest[i * 2] = Saturate(dest[i * 2] + std::llround(v[0] * impl_->gain));
			dest[i * 2 + 1] = Saturate(dest[i * 2 + 1] + std::llround(v[1] * impl_->gain));
		}
	}

	void OPK::SetVolume(int db)
	{
		db = std::min(db, 20);
		impl_->gain = db > -192 ? std::pow(10.0, db / 40.0) : 0.0;
	}

	void OPK::SetDACCurve(bool enable)
	{
		impl_->core.SetDacCurve(enable);
	}

	void OPK::SetChannelMask(unsigned int mask)
	{
		impl_->core.SetMask(mask);
	}
}
