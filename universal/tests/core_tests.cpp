// Offline tests for warp_core.h: g++ -std=c++20 core_tests.cpp && ./a.out
#include "../src/warp_core.h"
#include <cstdio>
#include <cstdlib>

static int failures = 0;
#define CHECK(cond)                                                                \
	do                                                                             \
	{                                                                              \
		if (!(cond))                                                               \
		{                                                                          \
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                \
			failures++;                                                            \
		}                                                                          \
	} while (0)
static bool near(double a, double b, double eps = 1e-6) { return std::fabs(a - b) <= eps; }

static void timeline()
{
	static ufw::Timeline<64> t;
	CHECK(t.newest() == 0);
	CHECK(t.at(0).sum_x == 0);
	for (int i = 1; i <= 10; i++)
		t.push(2, -1, i * 1000);
	CHECK(t.newest() == 10);
	CHECK(t.at(10).sum_x == 20 && t.at(10).sum_y == -10);
	CHECK(t.at(4).sum_x == 8);
	CHECK(t.at(99).sum_x == 20); // past the newest: the newest
	CHECK(t.at_or_before(5500, 10) == 5);
	CHECK(t.at_or_before(500, 10) == 0);
	double vx, vy;
	t.velocity(10000, 8000, vx, vy);
	CHECK(near(vx, 2000) && near(vy, -1000)); // 2 counts a millisecond
	t.velocity(30000, 8000, vx, vy);
	CHECK(vx == 0 && vy == 0); // gone quiet
	// Wrap-around: old reports are clamped to the oldest kept.
	for (int i = 0; i < 200; i++)
		t.push(1, 0, 20000 + i);
	CHECK(t.newest() == 210);
	CHECK(t.at(3).sum_x == t.at(210 - 62).sum_x);
}

static void history()
{
	ufw::FrameHistory h;
	CHECK(h.rendered(1) == 0);
	h.push(5);
	CHECK(h.rendered(0) == 5 && h.rendered(1) == 5);
	h.push(9);
	h.push(14);
	CHECK(h.rendered(0) == 14);
	CHECK(h.rendered(1) == 9);
	CHECK(h.rendered(2) == 5);
	CHECK(h.rendered(50) <= 14); // clamped, never past the newest
}

static void warp()
{
	static ufw::Timeline<1024> t;
	ufw::Settings s;
	s.counts_per_360 = 3600; // 0.1 degrees a count
	// 100 reports of +1 x, +2 y, one every millisecond.
	for (int i = 1; i <= 100; i++)
		t.push(1, 2, i * 1000);
	// The game read report 40 for the frame on screen.
	ufw::Warp w = ufw::compute_warp(t, 40, 100000, s);
	CHECK(w.valid && w.dx == 60 && w.dy == 120);
	CHECK(near(w.yaw, 6.0 * ufw::PI / 180));
	CHECK(near(w.pitch, -12.0 * ufw::PI / 180)); // mouse y down the desk looks down
	s.invert_y = true;
	w = ufw::compute_warp(t, 40, 100000, s);
	CHECK(near(w.pitch, 12.0 * ufw::PI / 180));
	s.invert_y = false;
	// Input delay of 30 ms: aim at report 70.
	s.delay_ms = 30;
	w = ufw::compute_warp(t, 40, 100000, s);
	CHECK(w.dx == 30);
	// More delay than the frame's age: no warp, never backwards.
	s.delay_ms = 90;
	w = ufw::compute_warp(t, 40, 100000, s);
	CHECK(w.dx == 0 && w.yaw == 0);
	s.delay_ms = 0;
	// Draw ahead 10 ms at 1000 counts/s: +10 counts.
	s.ahead_ms = 10;
	w = ufw::compute_warp(t, 40, 100000, s);
	CHECK(near(w.yaw, 7.0 * ufw::PI / 180, 1e-3));
	s.ahead_ms = 0;
	// The largest warp holds.
	s.max_deg = 5;
	w = ufw::compute_warp(t, 0, 100000, s);
	CHECK(near(w.yaw, 5.0 * ufw::PI / 180));
	// Uncalibrated: nothing.
	s.counts_per_360 = 0;
	CHECK(!ufw::compute_warp(t, 0, 100000, s).valid);
}

static void calibration()
{
	ufw::Calibrator c;
	CHECK(c.end(500) == 0);
	c.begin(1000);
	CHECK(c.running() && c.so_far(1500) == 500);
	CHECK(near(c.end(-7000), 8000)); // turned left: still one turn
	c.begin(0);
	CHECK(c.end(20) == 0); // too small to be a turn
}

static void projection()
{
	double tx, ty;
	ufw::lens(90, true, 16.0 / 9.0, tx, ty);
	CHECK(near(tx, 1.0));
	CHECK(near(ty, 9.0 / 16.0));
	double su, sv;
	// No turn: the same point.
	CHECK(ufw::source_of(0.3, 0.7, 0, 0, 0, tx, ty, su, sv) && near(su, 0.3) && near(sv, 0.7));
	// Turned right by half the field of view: the middle comes from the right edge of the drawn picture.
	CHECK(ufw::source_of(0.5, 0.5, 45 * ufw::PI / 180, 0, 0, tx, ty, su, sv) && near(su, 1.0) && near(sv, 0.5));
	// Turned left: from the left.
	CHECK(ufw::source_of(0.5, 0.5, -45 * ufw::PI / 180, 0, 0, tx, ty, su, sv) && near(su, 0.0));
	// Looked up: the middle comes from higher up (smaller v).
	CHECK(ufw::source_of(0.5, 0.5, 0, 0.1, 0, tx, ty, su, sv) && sv < 0.5 && near(su, 0.5));
	CHECK(near(sv, 0.5 - std::tan(0.1) / ty * 0.5));
	// Behind the camera.
	CHECK(!ufw::source_of(0.5, 0.5, ufw::PI, 0, 0, tx, ty, su, sv));
	// World up: looking straight ahead it is the same as the camera's up.
	double su2, sv2;
	ufw::source_of(0.2, 0.3, 0.05, 0, 0, tx, ty, su, sv);
	ufw::source_of(0.2, 0.3, 0.05, 0, 1e-9, tx, ty, su2, sv2);
	CHECK(near(su, su2) && near(sv, sv2));
	// Looking 60 degrees down, a turn spins the view around the point straight below (under the middle of the
	// screen): the middle comes from the right and a little lower. Looking up, around the point overhead: from the
	// right and a little higher. A turn around the camera's own up would keep it level.
	ufw::source_of(0.5, 0.5, 0.1, 0, -60 * ufw::PI / 180, tx, ty, su, sv);
	CHECK(su > 0.5 && sv > 0.5);
	ufw::source_of(0.5, 0.5, 0.1, 0, 60 * ufw::PI / 180, tx, ty, su, sv);
	CHECK(su > 0.5 && sv < 0.5);
	ufw::source_of(0.5, 0.5, 0.1, 0, 0, tx, ty, su, sv);
	CHECK(near(sv, 0.5));
}

static void pitch_estimate()
{
	ufw::Settings s;
	s.counts_per_360 = 3600;
	ufw::PitchEstimate p;
	p.add(-300, s); // 30 degrees up
	CHECK(near(p.radians(), 30 * ufw::PI / 180));
	p.add(-3000, s); // far past the top
	CHECK(near(p.radians(), 89 * ufw::PI / 180));
	p.add(890, s); // back down to level
	CHECK(near(p.radians(), 0, 1e-9));
}

int main()
{
	timeline();
	history();
	warp();
	calibration();
	projection();
	pitch_estimate();
	if (failures == 0)
		printf("all core tests passed\n");
	return failures == 0 ? 0 : 1;
}
