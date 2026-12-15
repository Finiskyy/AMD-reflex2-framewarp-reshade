#pragma once
// Universal Frame Warp: the parts with no Windows or graphics in them, so that they can be tested anywhere.
//
//   - Timeline: every relative mouse report as it arrives, numbered from 1, with the running sum of its counts.
//   - FrameHistory: for each frame the effects ran on, the newest report the game had read by then.
//   - compute_warp(): how far the camera has turned since the game read the mouse for the frame on screen.
//
// Angles are radians. Yaw is positive to the right, pitch positive upwards.

#include <atomic>
#include <cmath>
#include <cstdint>

namespace ufw
{
constexpr double PI = 3.14159265358979323846;

struct Report
{
	int64_t sum_x = 0, sum_y = 0; // the counts of every report up to and including this one
	uint64_t us = 0;              // when it arrived
};

// One writer (the input thread), any number of readers. Reports are numbered from 1; 0 means "none yet" and
// reads as all zeros.
template <uint64_t N = 16384>
class Timeline
{
public:
	static constexpr uint64_t CAPACITY = N;

	// Returns the new report's number.
	uint64_t push(int32_t dx, int32_t dy, uint64_t us)
	{
		const uint64_t n = count_.load(std::memory_order_relaxed) + 1;
		const Report &last = ring_[(n - 1) % N];
		Report &one = ring_[n % N];
		one.sum_x = last.sum_x + dx;
		one.sum_y = last.sum_y + dy;
		one.us = us;
		count_.store(n, std::memory_order_release);
		return n;
	}
	uint64_t newest() const { return count_.load(std::memory_order_acquire); }
	// Report n, or the oldest still kept if n has been overwritten, or zeros for n == 0.
	Report at(uint64_t n) const
	{
		const uint64_t newest_n = newest();
		if (n > newest_n)
			n = newest_n;
		if (n == 0)
			return {};
		if (newest_n - n >= N - 2)
			n = newest_n - (N - 2);
		return ring_[n % N];
	}
	// The newest report that arrived at or before `us` (0 if none is kept), searched back from `from`.
	uint64_t at_or_before(uint64_t us, uint64_t from) const
	{
		const uint64_t newest_n = newest();
		if (from > newest_n)
			from = newest_n;
		const uint64_t oldest = newest_n > N - 2 ? newest_n - (N - 2) : 1;
		for (uint64_t n = from; n >= oldest && n != 0; n--)
			if (ring_[n % N].us <= us)
				return n;
		return 0;
	}
	// Counts per second over the reports of the last `window_us` before `now_us` (zeros if too few).
	void velocity(uint64_t now_us, uint64_t window_us, double &vx, double &vy) const
	{
		vx = vy = 0;
		const uint64_t newest_n = newest();
		if (newest_n < 2)
			return;
		const Report last = at(newest_n);
		// A mouse that has gone quiet is not turning.
		if (now_us > last.us && now_us - last.us > window_us)
			return;
		const uint64_t first_n = at_or_before(last.us > window_us ? last.us - window_us : 0, newest_n);
		if (first_n == 0 || first_n == newest_n)
			return;
		const Report first = at(first_n);
		const double span = static_cast<double>(last.us - first.us) / 1e6;
		if (span <= 0)
			return;
		vx = static_cast<double>(last.sum_x - first.sum_x) / span;
		vy = static_cast<double>(last.sum_y - first.sum_y) / span;
	}

private:
	Report ring_[N] = {};
	std::atomic<uint64_t> count_{0};
};

// What the game had read when each frame reached the effects. Render thread only.
class FrameHistory
{
public:
	static constexpr uint32_t DEPTH = 8;
	void push(uint64_t game_took, uint64_t read_us = 0)
	{
		frames_++;
		took_[frames_ % DEPTH] = game_took;
		read_us_[frames_ % DEPTH] = read_us;
	}
	// The report the frame on screen was simulated with, if the game shows a frame `lag` frames after it reads
	// the mouse for it (0: read, simulated and shown in the same frame).
	uint64_t rendered(uint32_t lag) const
	{
		if (lag >= DEPTH - 1)
			lag = DEPTH - 2;
		if (frames_ <= lag)
			return took_[1 % DEPTH] * (frames_ > 0);
		return took_[(frames_ - lag) % DEPTH];
	}
	// When the game read the mouse for that frame (as pushed; 0 if unknown).
	uint64_t rendered_read_us(uint32_t lag) const
	{
		if (lag >= DEPTH - 1)
			lag = DEPTH - 2;
		if (frames_ <= lag)
			return 0;
		return read_us_[(frames_ - lag) % DEPTH];
	}
	uint64_t frames() const { return frames_; }
	void clear() { *this = {}; }

private:
	uint64_t took_[DEPTH] = {};
	uint64_t read_us_[DEPTH] = {};
	uint64_t frames_ = 0;
};

// The game's own frame generation (FSR 3, DLSS, XeSS frame generation): it shows frames the game did not simulate,
// made between two it did. The game then reads the mouse once for every two (or more) frames shown, so while the mouse
// moves, about half the frames shown come with no read. Fed once per frame shown.
class FrameGenDetector
{
public:
	// game_read: the game read the mouse since the previous frame shown; mouse_moved: reports arrived meanwhile.
	void frame(bool game_read, bool mouse_moved)
	{
		if (!mouse_moved)
			return; // (a still mouse tells nothing: the game has nothing to read)
		window_[count_ % WINDOW] = !game_read;
		count_++;
		if (count_ < WINDOW)
			return;
		int unread = 0;
		for (uint32_t i = 0; i < WINDOW; i++)
			unread += window_[i];
		const double share = static_cast<double>(unread) / WINDOW;
		// (With hysteresis: games that read the mouse late in a frame now and then miss one.)
		if (factor_ == 1 && share > 0.35)
			factor_ = share > 0.6 ? 3 : 2;
		else if (factor_ > 1 && share < 0.2)
			factor_ = 1;
		else if (factor_ > 1)
			factor_ = share > 0.6 ? 3 : 2;
	}
	// Frames shown for each frame the game simulates: 1 without frame generation.
	int factor() const { return factor_; }
	void reset() { *this = {}; }

private:
	static constexpr uint32_t WINDOW = 48;
	bool window_[WINDOW] = {};
	uint64_t count_ = 0;
	int factor_ = 1;
};

// How long ago the camera of the frame being shown was read from the mouse, for games with frame generation. Frames
// shown are evenly spaced, and a made-up frame shows the camera halfway between two simulated ones, so one delay fits
// every frame shown: it is measured on the simulated ones, and the warp then aims at the mouse as it was that long ago.
class ShownDelay
{
public:
	// A simulated frame: shown at now_us, made from the mouse as read at read_us.
	void simulated(uint64_t now_us, uint64_t read_us)
	{
		if (read_us == 0 || read_us > now_us)
			return;
		const double d = static_cast<double>(now_us - read_us);
		if (d > 250000)
			return; // (a stall, or a game that stopped reading)
		delay_us_ = delay_us_ == 0 ? d : delay_us_ + (d - delay_us_) * 0.1;
	}
	uint64_t delay_us() const { return static_cast<uint64_t>(delay_us_); }
	void reset() { delay_us_ = 0; }

private:
	double delay_us_ = 0;
};

// Averages for the on-screen counter, over about half a second.
class Average
{
public:
	void add(double v, uint64_t now_us)
	{
		sum_ += v;
		n_++;
		if (!started_)
		{
			started_ = true;
			start_us_ = now_us;
		}
		if (now_us - start_us_ >= 500000)
		{
			value_ = sum_ / n_;
			rate_ = n_ * 1e6 / static_cast<double>(now_us - start_us_);
			sum_ = 0;
			n_ = 0;
			start_us_ = now_us;
		}
	}
	double value() const { return value_; } // the last half second's mean
	double rate() const { return rate_; }   // and how many a second were added
	void reset() { *this = {}; }

private:
	double sum_ = 0, value_ = 0, rate_ = 0;
	uint64_t n_ = 0, start_us_ = 0;
	bool started_ = false;
};

struct Settings
{
	double counts_per_360 = 0;  // mouse counts for one full turn in the game (from the calibration); 0: unknown
	double pitch_scale = 1;     // vertical sensitivity relative to horizontal
	bool invert_y = false;
	uint32_t frame_lag = 1;     // frames between the game reading the mouse and showing its frame
	double ahead_ms = 0;        // draw ahead: aim where the mouse will point this much later
	double delay_ms = 0;        // input delay: aim where the mouse pointed this much earlier
	double max_deg = 15;        // never turn the picture further than this (for either axis)
	bool world_up = false;      // turn around the world's up and not the camera's (needs a pitch estimate)
};

struct Warp
{
	double yaw = 0, pitch = 0;
	int64_t dx = 0, dy = 0; // the counts it came from
	bool valid = false;
	bool limited = false; // cut down to the largest warp
};

inline double radians_per_count(const Settings &s)
{
	return s.counts_per_360 > 0 ? 2 * PI / s.counts_per_360 : 0;
}

template <uint64_t N>
Warp compute_warp(const Timeline<N> &mouse, uint64_t rendered_report, uint64_t now_us, const Settings &s)
{
	Warp w;
	const double k = radians_per_count(s);
	if (k == 0)
		return w;
	const uint64_t newest_n = mouse.newest();
	uint64_t target_n = newest_n;
	if (s.delay_ms > 0)
	{
		const uint64_t delay_us = static_cast<uint64_t>(s.delay_ms * 1000);
		target_n = now_us > delay_us ? mouse.at_or_before(now_us - delay_us, newest_n) : 0;
	}
	if (target_n < rendered_report)
		target_n = rendered_report;
	const Report from = mouse.at(rendered_report), to = mouse.at(target_n);
	double dx = static_cast<double>(to.sum_x - from.sum_x), dy = static_cast<double>(to.sum_y - from.sum_y);
	if (s.ahead_ms > 0)
	{
		double vx, vy;
		mouse.velocity(now_us, 8000, vx, vy);
		dx += vx * s.ahead_ms / 1000;
		dy += vy * s.ahead_ms / 1000;
	}
	w.dx = to.sum_x - from.sum_x;
	w.dy = to.sum_y - from.sum_y;
	const double most = s.max_deg * PI / 180;
	auto clamp = [most](double v) { return v > most ? most : v < -most ? -most : v; };
	const double yaw = dx * k, pitch = -dy * k * s.pitch_scale * (s.invert_y ? -1 : 1); // (mouse y grows towards the player: down)
	w.yaw = clamp(yaw);
	w.pitch = clamp(pitch);
	w.limited = w.yaw != yaw || w.pitch != pitch;
	w.valid = true;
	return w;
}

// An estimate of how far up the camera looks, from the mouse alone: the sum of the vertical turns, held inside the
// game's limits. Starts level; pushing against a limit brings it back in step with the game.
class PitchEstimate
{
public:
	void add(int64_t dy, const Settings &s, double limit_deg = 89)
	{
		const double limit = limit_deg * PI / 180;
		pitch_ += -static_cast<double>(dy) * radians_per_count(s) * s.pitch_scale * (s.invert_y ? -1 : 1);
		if (pitch_ > limit)
			pitch_ = limit;
		if (pitch_ < -limit)
			pitch_ = -limit;
	}
	double radians() const { return pitch_; }
	void reset() { pitch_ = 0; }

private:
	double pitch_ = 0;
};

// Calibration: line the crosshair up with something, begin, turn exactly once around (either way) until it is
// lined up again, end.
class Calibrator
{
public:
	void begin(int64_t sum_x)
	{
		start_ = sum_x;
		running_ = true;
	}
	// The counts for one full turn, or 0 if it was not running or the turn was implausibly small.
	double end(int64_t sum_x)
	{
		if (!running_)
			return 0;
		running_ = false;
		const double counts = std::fabs(static_cast<double>(sum_x - start_));
		return counts >= 100 ? counts : 0;
	}
	bool running() const { return running_; }
	int64_t so_far(int64_t sum_x) const { return running_ ? sum_x - start_ : 0; }

private:
	int64_t start_ = 0;
	bool running_ = false;
};

// --- The same projection the shader uses, for tests ---------------------------------------------------------------

struct Vec3
{
	double x, y, z;
};

inline Vec3 rotate_axis(Vec3 v, Vec3 k, double angle)
{
	const double c = std::cos(angle), s = std::sin(angle);
	const Vec3 kxv = {k.y * v.z - k.z * v.y, k.z * v.x - k.x * v.z, k.x * v.y - k.y * v.x};
	const double kdv = k.x * v.x + k.y * v.y + k.z * v.z;
	return {v.x * c + kxv.x * s + k.x * kdv * (1 - c), v.y * c + kxv.y * s + k.y * kdv * (1 - c), v.z * c + kxv.z * s + k.z * kdv * (1 - c)};
}

// For a point (u, v) of the warped picture (0..1, v down), the point of the rendered picture to take it from.
// tan_x, tan_y: tangents of half the field of view. camera_pitch: how far up the rendered camera looks (for
// world_up; 0 turns around the camera's own up). Returns false if it lies behind the rendered camera.
inline bool source_of(double u, double v, double yaw, double pitch, double camera_pitch, double tan_x, double tan_y, double &su, double &sv)
{
	Vec3 r = {(u * 2 - 1) * tan_x, (1 - v * 2) * tan_y, 1};
	// Pitch (around the camera's right), then yaw (around the up axis as the rendered camera sees it).
	r = rotate_axis(r, {-1, 0, 0}, pitch);
	r = rotate_axis(r, {0, std::cos(camera_pitch), std::sin(camera_pitch)}, yaw);
	if (r.z <= 1e-6)
		return false;
	su = (r.x / r.z / tan_x) * 0.5 + 0.5;
	sv = 0.5 - (r.y / r.z / tan_y) * 0.5;
	return true;
}

inline void lens(double fov_deg, bool horizontal, double aspect, double &tan_x, double &tan_y)
{
	const double t = std::tan(fov_deg * PI / 360);
	if (horizontal)
	{
		tan_x = t;
		tan_y = t / aspect;
	}
	else
	{
		tan_y = t;
		tan_x = t * aspect;
	}
}
} // namespace ufw
