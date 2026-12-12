#!/bin/bash
# Test bench for the day/night decision in daynightd (burbu_luz.h).
#
#   herramientas/banco-luz.sh [c compiler]
#
# Takes files/burbu_luz.h out of our daynightd patch, exactly as it ships,
# and drives it the way daynightd does (5 s between switches, 30 readings
# of cooldown after one, both skipped by an urgent switch), one reading a
# second, against a model of the scene: the camera's exposure follows all
# the light it gets, the scene's own plus the IR's when the IR is on, and
# the colour of that light moves from the IR's towards daylight as the
# daylight grows. Cases: a whole night with the IR lighting a near wall
# (the old bug), dawn, dusk, a passing shadow, a dark that is still
# moving, a false day that must go back at once and back off, start-up in
# half light, start-up with the IR lit, no colour reported, colour noise,
# exposure still walking after the IR comes on, a darker night than the
# one learnt, a day forced by hand, the threshold itself, and the IR-off
# probe before a day (a lasting and a passing reflection, and dawn).
# Prints OK/FAIL per case and exits 1 if any case fails.
#
# BurbuMara (c) Nebur692 - GPL-2.0
set -u
CC=${1:-gcc}
REPO=$(cd "$(dirname "$0")/.." && pwd)
PATCH=$REPO/parches/thingino-daynightd/0100-burbumara-luz.patch
BASE=$(mktemp -d "${TMPDIR:-/tmp}/burbumara-banco-luz.XXXXXX")
trap 'rm -r -- "${BASE:?}"' EXIT

# The new file in the patch: its lines start with "+" after its "+++" line.
awk '/^\+\+\+ b\/files\/burbu_luz.h/{on=1; next}
     on && /^diff /{exit}
     on && /^@@/{next}
     on && /^\+/{print substr($0, 2)}' "$PATCH" >"$BASE/burbu_luz.h"
grep -q "luz_step" "$BASE/burbu_luz.h" || { echo "FAIL burbu_luz.h not found in $PATCH"; exit 1; }

cat >"$BASE/banco.c" <<'EOF'
#include "burbu_luz.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

/* The night threshold daynightd uses by default: 25 % = exposure 146000. */
#define THR 1124683

static int fails;
static void check(const char *name, int ok, const char *detail)
{
	printf("%s %s%s%s\n", ok ? "OK  " : "FAIL", name, ok ? "" : ": ", ok ? "" : detail);
	if (!ok)
		fails++;
}

static int to_log2(double ev) { return (int)lround(65536.0 * log2(ev)); }

/* The scene: amb = exposure the scene's own light needs (higher is
 * darker); with the IR on, the IR alone needs ir. Colour: the IR's own
 * (280/284, read on the camera at night) moving towards daylight's. */
typedef struct {
	double amb, ir;
	int colour; /* 0: the camera reports no white balance */
	int r_ir, b_ir, r_day, b_day;
} scene_t;

typedef struct {
	luz_t l;
	luz_cfg_t c;
	int mode, cool, since, t;
	int to_day, to_night, urgent, last_switch_t;
	int days_failed; /* days that went back within 10 s */
	int probe;       /* the IR-off probe runs before an automatic day */
	int probes, probes_failed;
	int sig, r, b;
	const char *why;
} sim_t;

static void sim_start(sim_t *s)
{
	memset(s, 0, sizeof(*s));
	luz_init(&s->l);
	s->c.night_thr = THR;
	s->c.night_count = 6;
	s->mode = -1;
	s->since = 1000;
	s->last_switch_t = -1000;
}

static void reading(sim_t *s, const scene_t *sc)
{
	double light = 1.0 / sc->amb + (s->mode == LUZ_NIGHT ? 1.0 / sc->ir : 0.0);
	double ev = 1.0 / light;
	double f = (1.0 / sc->amb) / light; /* share of the scene's own light */
	s->sig = to_log2(ev);
	s->r = sc->colour ? (int)lround(sc->r_ir + f * (sc->r_day - sc->r_ir)) : 0;
	s->b = sc->colour ? (int)lround(sc->b_ir + f * (sc->b_day - sc->b_ir)) : 0;
	if (s->mode == LUZ_DAY) { /* no IR: the colour is the scene's own */
		s->r = sc->colour ? sc->r_day : 0;
		s->b = sc->colour ? sc->b_day : 0;
	}
}

static void do_switch(sim_t *s, luz_out_t o)
{
	if (o.target == LUZ_NIGHT && s->mode == LUZ_DAY && s->t - s->last_switch_t <= 10)
		s->days_failed++;
	if (o.target == LUZ_DAY) s->to_day++; else s->to_night++;
	if (o.urgent) s->urgent++;
	s->mode = o.target;
	s->since = 0;
	s->last_switch_t = s->t;
	s->why = o.why;
	luz_switched(&s->l, o.target, true);
}

/* One second, the way daynightd's main loop treats it. */
static void tick(sim_t *s, const scene_t *sc)
{
	s->t++;
	s->since++;
	reading(s, sc);
	if (s->mode == -1) {
		luz_out_t o = luz_step(&s->l, &s->c, s->sig, s->r, s->b);
		if (o.target != LUZ_UNKNOWN) {
			do_switch(s, o);
			s->cool = o.target == LUZ_NIGHT ? 15 : 0;
		}
		return;
	}
	if (s->l.mode != (luz_mode_t)s->mode)
		luz_switched(&s->l, (luz_mode_t)s->mode, false);
	luz_out_t o = luz_step(&s->l, &s->c, s->sig, s->r, s->b);
	if (o.target != s->mode && o.target != LUZ_UNKNOWN) {
		if (o.urgent)
			s->cool = 0;
		if (!o.urgent && s->since < 5)
			return;
		if (s->cool > 0) {
			s->cool--;
			return;
		}
		/* The IR-off probe: the LEDs off a moment, the scene on its own light. */
		if (s->probe && s->mode == LUZ_NIGHT && o.target == LUZ_DAY) {
			s->probes++;
			if (!luz_probe_day(&s->c, to_log2(sc->amb))) {
				s->probes_failed++;
				luz_probe_failed(&s->l);
				return;
			}
		}
		do_switch(s, o);
		s->cool = 30;
	} else if (s->cool > 0) {
		s->cool--;
	}
}

static scene_t window_night(void)
{
	/* The window at night: the IR alone needs exposure 125 (measured,
	 * a near wall), the scene's own light 300000 (dark). */
	scene_t sc = { 300000, 125, 1, 280, 284, 420, 330 };
	return sc;
}

static void run(sim_t *s, scene_t *sc, int seconds)
{
	for (int i = 0; i < seconds; i++)
		tick(s, sc);
}

/* Exposure from a to b, log-linear, over the given seconds. */
static void ramp(sim_t *s, scene_t *sc, double a, double b, int seconds, int *first_day_t, double *amb_at_day)
{
	for (int i = 0; i < seconds; i++) {
		sc->amb = exp(log(a) + (log(b) - log(a)) * i / (seconds - 1));
		int before = s->to_day;
		tick(s, sc);
		if (first_day_t && s->to_day > before && *first_day_t < 0) {
			*first_day_t = s->t;
			*amb_at_day = sc->amb;
		}
	}
}

int main(void)
{
	sim_t s;
	scene_t sc;
	char d[256];

	/* 1. The old bug: a whole night with the IR lighting a near wall. */
	sim_start(&s); sc = window_night();
	run(&s, &sc, 4 * 3600);
	snprintf(d, sizeof d, "mode=%d to_day=%d to_night=%d", s.mode, s.to_day, s.to_night);
	check("night: the IR on a near wall is not daylight", s.mode == LUZ_NIGHT && s.to_day == 0 && s.to_night == 1, d);
	snprintf(d, sizeof d, "base_ev=%d (IR-lit reading %d)", s.l.base_ev, to_log2(1 / (1 / 300000.0 + 1 / 125.0)));
	check("night: baseline is the settled IR-lit reading", s.l.based && abs(s.l.base_ev - to_log2(1 / (1 / 300000.0 + 1 / 125.0))) < 2000, d);

	/* 2. Dawn: daylight grows over an hour (300000 -> 20). */
	{
		int t_day = -1; double amb_day = 0;
		ramp(&s, &sc, 300000, 20, 3600, &t_day, &amb_day);
		run(&s, &sc, 600);
		snprintf(d, sizeof d, "to_day=%d to_night=%d failed=%d amb at day=%.0f why=%s", s.to_day, s.to_night, s.days_failed, amb_day, s.why ? s.why : "-");
		check("dawn: one day, and it holds", s.mode == LUZ_DAY && s.to_day == 1 && s.to_night == 1 && s.days_failed == 0, d);
		check("dawn: day comes while the morning is still dim (exposure > 150)", amb_day > 150, d);
	}

	/* 3. Dusk: from day (exposure 50) to dark (300000) over an hour. */
	{
		sim_start(&s); sc = window_night(); sc.amb = 50;
		run(&s, &sc, 60);
		int n0 = s.to_night;
		double amb_night = 0;
		for (int i = 0; i < 3600; i++) {
			sc.amb = exp(log(50) + (log(300000) - log(50)) * i / 3599.0);
			int before = s.to_night;
			tick(&s, &sc);
			if (s.to_night > before && amb_night == 0)
				amb_night = sc.amb;
		}
		run(&s, &sc, 3600);
		snprintf(d, sizeof d, "start=%d to_night=%d to_day=%d amb at night=%.0f", s.to_day, s.to_night - n0, s.to_day, amb_night);
		check("dusk: one night at the threshold, and it holds", s.mode == LUZ_NIGHT && s.to_night - n0 == 1 && s.to_day == 1 && amb_night > 120000 && amb_night < 200000, d);
	}

	/* 4. A passing shadow: 5 dark seconds in daylight. */
	sim_start(&s); sc = window_night(); sc.amb = 500;
	run(&s, &sc, 60);
	sc.amb = 400000; run(&s, &sc, 5);
	sc.amb = 500; run(&s, &sc, 60);
	snprintf(d, sizeof d, "to_night=%d", s.to_night);
	check("day: a 5 s shadow is not night", s.mode == LUZ_DAY && s.to_night == 0, d);

	/* 5. A dark that is still moving does not count until it stands. */
	sim_start(&s); sc = window_night(); sc.amb = 500;
	run(&s, &sc, 60);
	{
		int t0 = s.t, t_night = -1;
		sc.amb = 160000;
		for (int i = 0; i < 40; i++) { /* darker by 20 % a second, then stands */
			if (i < 20) sc.amb *= 1.2;
			int before = s.to_night;
			tick(&s, &sc);
			if (s.to_night > before && t_night < 0) t_night = s.t - t0;
		}
		snprintf(d, sizeof d, "night after %d s", t_night);
		check("day: a dark still moving waits until it stands", t_night >= 20 + 5 && t_night <= 20 + 10, d);
	}

	/* 6a. A reflection that stays: the IR-lit scene looks a stop brighter
	 * for good, but without the IR it is dark. One try, back at once, and
	 * the night learnt again with the reflection in it: no more tries. */
	{
		sim_start(&s); sc = window_night();
		run(&s, &sc, 120);
		sc.ir = 60;
		run(&s, &sc, 3600);
		snprintf(d, sizeof d, "days=%d nights=%d urgent=%d mode=%d", s.to_day, s.to_night, s.urgent, s.mode);
		check("lasting reflection: one try, back urgently, then the night holds", s.to_day == 1 && s.to_night == 2 && s.urgent == 1 && s.mode == LUZ_NIGHT, d);
	}

	/* 6b. A reflection that comes and goes (20 s of every minute): every
	 * false day goes back at once, and the tries back off up to 5 min. */
	{
		sim_start(&s); sc = window_night();
		run(&s, &sc, 120);
		int worst = 0, prev_day_t = -1, min_gap = 1 << 30;
		for (int i = 0; i < 3600; i++) {
			int before_d = s.to_day, before_n = s.to_night;
			sc.ir = (i % 60) < 20 ? 60 : 125;
			tick(&s, &sc);
			if (s.to_day > before_d) {
				if (prev_day_t >= 0 && s.t - prev_day_t < min_gap) min_gap = s.t - prev_day_t;
				prev_day_t = s.t;
			}
			if (s.to_night > before_n && prev_day_t >= 0 && s.t - prev_day_t > worst) worst = s.t - prev_day_t;
		}
		snprintf(d, sizeof d, "days=%d back=%d urgent=%d longest day=%d s", s.to_day, s.to_night - 1, s.urgent, worst);
		check("false day: goes back within 8 s, urgently", s.to_day > 0 && s.to_night - 1 == s.to_day && s.urgent == s.to_day && worst <= 8, d);
		snprintf(d, sizeof d, "days in an hour=%d, closest two=%d s", s.to_day, min_gap);
		check("false day: backs off (<= 16 tries an hour, none within 30 s)", s.to_day <= 16 && min_gap >= 30, d);
		check("false day: the back-off tops out at 5 min", s.l.lock_next == LUZ_LOCK_MAX, d);
		/* And when real daylight comes, the next try holds and the back-off starts over. */
		sc.ir = 125; sc.amb = 20;
		run(&s, &sc, 400);
		snprintf(d, sizeof d, "mode=%d lock_next=%d", s.mode, s.l.lock_next);
		check("false day: real daylight later still wins, back-off reset", s.mode == LUZ_DAY && s.l.lock_next == 0, d);
	}

	/* 7. Start-up in half light (between the old thresholds): day, not night. */
	sim_start(&s); sc = window_night(); sc.amb = 2000;
	run(&s, &sc, 120);
	snprintf(d, sizeof d, "mode=%d to_night=%d", s.mode, s.to_night);
	check("start-up in half light: day", s.mode == LUZ_DAY && s.to_night == 0 && s.to_day == 1, d);

	/* 8. Start-up in the dark: night in 2 readings. */
	sim_start(&s); sc = window_night();
	run(&s, &sc, 2);
	snprintf(d, sizeof d, "mode=%d", s.mode);
	check("start-up in the dark: night at once", s.mode == LUZ_NIGHT, d);

	/* 9. daynightd restarted at night with the IR still lit: the start-up
	 * reads a bright scene, tries day, and the trial sends it back. */
	sim_start(&s); sc = window_night();
	s.mode = -1;
	{
		/* The IR stays lit until the first switch: read as night-lit. */
		s.mode = LUZ_NIGHT; reading(&s, &sc); s.mode = -1;
		int lit = s.sig;
		luz_out_t o1 = luz_step(&s.l, &s.c, lit, s.r, s.b);
		luz_out_t o2 = luz_step(&s.l, &s.c, lit, s.r, s.b);
		do_switch(&s, o2);
		(void)o1;
		run(&s, &sc, 600);
		snprintf(d, sizeof d, "mode=%d days=%d nights=%d urgent=%d", s.mode, s.to_day, s.to_night, s.urgent);
		check("restart with the IR lit: back to night at once, and stays", s.mode == LUZ_NIGHT && s.to_day == 1 && s.to_night == 1 && s.urgent == 1, d);
	}

	/* 10. No colour reported: dawn still comes (on the brighter scene). */
	sim_start(&s); sc = window_night(); sc.colour = 0;
	run(&s, &sc, 600);
	{
		int t_day = -1; double amb_day = 0;
		ramp(&s, &sc, 300000, 20, 3600, &t_day, &amb_day);
		run(&s, &sc, 600);
		snprintf(d, sizeof d, "mode=%d to_day=%d amb at day=%.0f why=%s", s.mode, s.to_day, amb_day, s.why ? s.why : "-");
		check("no colour: dawn on the brighter scene alone", s.mode == LUZ_DAY && s.to_day == 1 && s.days_failed == 0, d);
	}

	/* 11. Colour noise at night: a 7 % blip every 10 s is not daylight. */
	sim_start(&s); sc = window_night();
	run(&s, &sc, 120);
	for (int i = 0; i < 3600; i++) {
		scene_t n = sc;
		if (i % 10 == 0) { n.r_ir = 300; n.b_ir = 305; }
		tick(&s, &n);
	}
	snprintf(d, sizeof d, "to_day=%d", s.to_day);
	check("night: single colour blips are not daylight", s.mode == LUZ_NIGHT && s.to_day == 0, d);

	/* 12. Exposure still walking after the IR comes on: the baseline waits. */
	sim_start(&s); sc = window_night();
	run(&s, &sc, 2); /* night */
	{
		/* The model is instant; walk the reading by hand from dark to lit. */
		luz_t w; luz_cfg_t c = { THR, 6 };
		luz_init(&w);
		luz_switched(&w, LUZ_NIGHT, true);
		int final = to_log2(125), sig = to_log2(300000);
		for (int i = 0; i < 12; i++) { /* 12 s of walking, then still */
			sig -= (sig - final) / 3;
			luz_step(&w, &c, sig, 280, 284);
		}
		int adopted_early = w.based;
		for (int i = 0; i < 10; i++)
			luz_step(&w, &c, final, 280, 284);
		snprintf(d, sizeof d, "adopted while walking=%d base=%d final=%d", adopted_early, w.base_ev, final);
		check("night: the baseline waits for the exposure to settle", w.based && abs(w.base_ev - final) < 2000, d);

		/* Never settles: adopted anyway after 20 readings. */
		luz_init(&w);
		luz_switched(&w, LUZ_NIGHT, true);
		for (int i = 0; i < 20; i++)
			luz_step(&w, &c, final + (i % 2) * 20000, 280, 284);
		snprintf(d, sizeof d, "based=%d", w.based);
		check("night: a never-settling exposure is adopted after 20 s", w.based, d);
	}

	/* 13. The night gets darker than the one learnt: the baseline follows,
	 * so the next brightening is measured against the real night. */
	{
		luz_t w; luz_cfg_t c = { THR, 6 };
		luz_init(&w);
		luz_switched(&w, LUZ_NIGHT, true);
		int lit = to_log2(125);
		for (int i = 0; i < 5; i++) luz_step(&w, &c, lit, 0, 0);
		int dark = to_log2(400);
		for (int i = 0; i < 5; i++) luz_step(&w, &c, dark, 0, 0);
		snprintf(d, sizeof d, "base=%d dark=%d", w.base_ev, dark);
		check("night: a darker night raises the baseline", w.base_ev == dark, d);
		luz_out_t o = { LUZ_NIGHT, false, NULL };
		for (int i = 0; i < 8; i++) o = luz_step(&w, &c, to_log2(200), 0, 0);
		snprintf(d, sizeof d, "target=%d", o.target);
		check("night: brighter than the darker night is day", o.target == LUZ_DAY, d);
	}

	/* 14. A day forced by hand at night: not on trial, no back-off. */
	{
		luz_t w; luz_cfg_t c = { THR, 6 };
		luz_init(&w);
		luz_switched(&w, LUZ_NIGHT, true);
		luz_switched(&w, LUZ_DAY, false);
		luz_out_t o = { LUZ_DAY, false, NULL };
		for (int i = 0; i < 6; i++) o = luz_step(&w, &c, to_log2(300000), 0, 0);
		snprintf(d, sizeof d, "target=%d urgent=%d trial=%d", o.target, o.urgent, w.trial_left);
		check("forced day: dark goes to night, not urgent", o.target == LUZ_NIGHT && !o.urgent && w.trial_left == 0, d);
		luz_switched(&w, LUZ_NIGHT, true);
		snprintf(d, sizeof d, "lock=%d", w.lock_left);
		check("forced day: no back-off after it", w.lock_left == 0, d);
	}

	/* 15. The threshold itself is not dark; one over it is. */
	{
		luz_t w; luz_cfg_t c = { THR, 1 };
		luz_init(&w);
		luz_switched(&w, LUZ_DAY, false);
		luz_out_t o = luz_step(&w, &c, THR, 0, 0);
		int at = o.target;
		o = luz_step(&w, &c, THR + 1, 0, 0);
		snprintf(d, sizeof d, "at=%d over=%d", at, o.target);
		check("threshold: equal is light, over is dark", at == LUZ_DAY && o.target == LUZ_NIGHT, d);
		o = luz_step(&w, &c, 0, 0, 0);
		check("no reading: nothing changes", o.target == LUZ_DAY, "a reading of 0 decided");
	}


	/* 16. The IR-off probe before every automatic day. */
	{
		/* A lasting reflection: the probe reads the dark, no day at all,
		 * and the night learnt again with the reflection in it. */
		sim_start(&s); s.probe = 1; sc = window_night();
		run(&s, &sc, 120);
		sc.ir = 60;
		run(&s, &sc, 3600);
		snprintf(d, sizeof d, "days=%d nights=%d probes=%d failed=%d mode=%d", s.to_day, s.to_night, s.probes, s.probes_failed, s.mode);
		check("probe: lasting reflection, no false day, one probe", s.to_day == 0 && s.to_night == 1 && s.probes == 1 && s.probes_failed == 1 && s.mode == LUZ_NIGHT, d);

		/* A reflection that comes and goes: never a day, the probes back off. */
		sim_start(&s); s.probe = 1; sc = window_night();
		run(&s, &sc, 120);
		for (int i = 0; i < 3600; i++) {
			sc.ir = (i % 60) < 20 ? 60 : 125;
			tick(&s, &sc);
		}
		snprintf(d, sizeof d, "days=%d probes=%d failed=%d lock_next=%d", s.to_day, s.probes, s.probes_failed, s.l.lock_next);
		check("probe: passing reflection, never a day", s.to_day == 0 && s.mode == LUZ_NIGHT, d);
		check("probe: backs off (<= 16 probes an hour)", s.probes <= 16 && s.probes == s.probes_failed, d);
		sc.ir = 125; sc.amb = 20;
		run(&s, &sc, 400);
		snprintf(d, sizeof d, "mode=%d days=%d failed=%d lock_next=%d", s.mode, s.to_day, s.days_failed, s.l.lock_next);
		check("probe: real daylight later still wins, back-off reset", s.mode == LUZ_DAY && s.to_day == 1 && s.days_failed == 0 && s.l.lock_next == 0, d);

		/* Dawn: one probe, it passes, and the day holds as before. */
		sim_start(&s); s.probe = 1; sc = window_night();
		run(&s, &sc, 600);
		int t_day = -1; double amb_day = 0;
		ramp(&s, &sc, 300000, 20, 3600, &t_day, &amb_day);
		run(&s, &sc, 600);
		snprintf(d, sizeof d, "days=%d probes=%d failed=%d amb at day=%.0f", s.to_day, s.probes, s.probes_failed, amb_day);
		check("probe: dawn passes at the first probe and holds", s.mode == LUZ_DAY && s.to_day == 1 && s.probes == 1 && s.probes_failed == 0 && s.days_failed == 0, d);
		check("probe: dawn still comes while the morning is dim (exposure > 150)", amb_day > 150, d);

		/* Settling while the LEDs are off: walking readings do not count. */
		int prev = 0, runs = 0, at = -1;
		int walk[] = { 900000, 800000, 700000, 650000, 650100, 650200, 650200 };
		for (int i = 0; i < 7; i++)
			if (luz_probe_settled(&prev, &runs, walk[i]) && at < 0) at = i;
		snprintf(d, sizeof d, "settled at reading %d", at);
		check("probe: settles on two still steps, not before", at == 5, d);
	}
	printf("%s\n", fails ? "SOME CASES FAILED" : "ALL OK");
	return fails ? 1 : 0;
}
EOF

"$CC" -std=c99 -O2 -Wall -Wextra -Werror -o "$BASE/banco" "$BASE/banco.c" -I"$BASE" -lm || { echo "FAIL the bench does not compile"; exit 1; }
"$BASE/banco"
