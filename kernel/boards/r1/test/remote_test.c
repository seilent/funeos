// SPDX-License-Identifier: GPL-2.0
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../../modules/sa_earpods_adc/remote_state.h"

#define NOREAD	-100000
#define IN1	3280
#define IDLE	1500

static int checks, failed;

#define CHECK(c, ...) do { \
	checks++; \
	if (!(c)) { \
		failed++; \
		printf("FAIL %s:%d: ", __FILE__, __LINE__); \
		printf(__VA_ARGS__); \
		printf("\n"); \
	} \
} while (0)

struct fix {
	int n;
	int *t, *ch1, *ch2, *sw;
	int ch1out, ch2rise;
};

static const char *dir;

static struct fix *fix_load(const char *name)
{
	char path[512], line[128];
	struct fix *f = calloc(1, sizeof(*f));
	FILE *fp;
	int cap = 8192, a, b, c, d, i, last2 = 0;
	char s2[32];

	snprintf(path, sizeof(path), "%s/%s.csv", dir, name);
	fp = fopen(path, "r");
	if (!fp) {
		printf("FAIL no fixture %s\n", path);
		exit(1);
	}
	f->t = malloc(cap * sizeof(int));
	f->ch1 = malloc(cap * sizeof(int));
	f->ch2 = malloc(cap * sizeof(int));
	f->sw = malloc(cap * sizeof(int));
	if (!fgets(line, sizeof(line), fp))
		exit(1);
	while (fgets(line, sizeof(line), fp)) {
		s2[0] = 0;
		if (sscanf(line, "%d,%d,%31[^,],%d", &a, &b, s2, &d) == 4) {
			c = atoi(s2);
		} else if (sscanf(line, "%d,%d,,%d", &a, &b, &d) == 3) {
			c = NOREAD;
		} else {
			continue;
		}
		if (f->n == cap) {
			cap *= 2;
			f->t = realloc(f->t, cap * sizeof(int));
			f->ch1 = realloc(f->ch1, cap * sizeof(int));
			f->ch2 = realloc(f->ch2, cap * sizeof(int));
			f->sw = realloc(f->sw, cap * sizeof(int));
		}
		if (c == NOREAD)
			c = last2;
		else
			last2 = c;
		f->t[f->n] = a;
		f->ch1[f->n] = b;
		f->ch2[f->n] = c;
		f->sw[f->n] = d;
		f->n++;
	}
	fclose(fp);
	f->ch1out = -1;
	f->ch2rise = -1;
	for (i = 0; i < f->n; i++) {
		if (f->ch1out < 0 && (f->ch1[i] < 2800 || f->ch1[i] >= 3300))
			f->ch1out = f->t[i];
	}
	for (i = 0; i < f->n && f->t[i] <= f->ch1out; i++)
		if (f->ch2[i] > 10) {
			f->ch2rise = f->t[i];
			break;
		}
	return f;
}

static int fix_at(const struct fix *f, int us)
{
	int lo = 0, hi = f->n - 1, m;

	if (us <= f->t[0])
		return 0;
	while (lo < hi) {
		m = (lo + hi + 1) / 2;
		if (f->t[m] <= us)
			lo = m;
		else
			hi = m - 1;
	}
	return lo;
}

struct ev {
	int code, value, ms;
};

struct sim;
typedef int (*src_fn)(struct sim *s, int what, long long us);

struct sim {
	struct remote r;
	struct remote_cfg c;
	unsigned int t0, t;
	long long el;
	src_fn src;
	const struct fix *fx;
	int fx_off;
	int req;
	int fail_on, fail_off;
	int nsw, nch1, nch2, passes;
	int pulses;
	int pulse_ms[64];
	int on_ms, on_at, off_at, first_off;
	int outside;
	struct ev ev[256];
	int nev;
	int plug_low_ms[16];
	int nplug;
	int rail_logs, sw_negs;
	int visits[16][2];
	int nvisit;
	int last_bad_ch1;
	int pulse_gap_min;
	int p[8];
};

static int sim_stock_keys;

static int rel_ms(const struct sim *s)
{
	return (int)(s->el / 1000);
}

static void sim_init(struct sim *s, unsigned int t0, src_fn src)
{
	memset(s, 0, sizeof(*s));
	remote_defaults(&s->c);
	s->c.stock_keys = sim_stock_keys;
	s->t0 = t0;
	s->t = t0;
	s->src = src;
	s->req = 1;
	s->last_bad_ch1 = -100000;
	s->pulse_gap_min = 1 << 30;
	s->first_off = -1;
	remote_init(&s->r, &s->c, t0);
}

static void visit(struct sim *s)
{
	if (s->nvisit && s->visits[s->nvisit - 1][0] == s->r.state)
		return;
	if (s->nvisit < 16) {
		s->visits[s->nvisit][0] = s->r.state;
		s->visits[s->nvisit][1] = rel_ms(s);
		s->nvisit++;
	}
}

static int visited(const struct sim *s, int st)
{
	int i;

	for (i = 0; i < s->nvisit; i++)
		if (s->visits[i][0] == st)
			return 1;
	return 0;
}

static void force(struct sim *s, int st)
{
	s->r.now = s->t;
	rs_enter(&s->r, st);
	if (st == RS_PROBE || st == RS_REMOTE) {
		s->r.bias_on = 1;
		s->on_at = rel_ms(s);
	}
	visit(s);
}

static void sim_run(struct sim *s, int until_ms)
{
	struct remote_in in;
	struct remote_out o;
	int same = 0, was, i, ret;
	long long us;
	unsigned int next;

	while (s->el < until_ms * 1000LL) {
		memset(&in, 0, sizeof(in));
		memset(&o, 0, sizeof(o));
		us = s->el;
		in.now = s->t;
		in.have = remote_due(&s->r, s->t);
		in.req = s->req;
		if (in.have & REMOTE_RD_SW) {
			in.sw = s->src(s, 0, us);
			s->nsw++;
		}
		if (in.have & REMOTE_RD_CH1) {
			in.ch1 = s->src(s, 1, us);
			s->nch1++;
			if (in.ch1 >= 0 && (in.ch1 < 2800 || in.ch1 >= 3300))
				s->last_bad_ch1 = us / 1000;
		}
		if (in.have & REMOTE_RD_CH2) {
			in.ch2 = s->src(s, 2, us);
			s->nch2++;
		}
		was = s->r.bias_on;
		remote_step(&s->r, &in, &o);
		s->passes++;
		if (o.bias != s->r.bias_on) {
			ret = 0;
			if (o.bias && s->fail_on) {
				s->fail_on--;
				ret = -EIO;
			} else if (!o.bias && s->fail_off) {
				s->fail_off--;
				ret = -EIO;
			}
			if (remote_rail(&s->r, o.bias, ret, &o))
				s->rail_logs++;
		}
		if (s->r.bias_on && !was) {
			if (s->pulses < 64)
				s->pulse_ms[s->pulses] = us / 1000;
			if (s->pulses && us / 1000 - s->last_bad_ch1 < s->pulse_gap_min)
				s->pulse_gap_min = us / 1000 - s->last_bad_ch1;
			s->pulses++;
			s->on_at = us / 1000;
		}
		if (!s->r.bias_on && was) {
			s->on_ms += us / 1000 - s->on_at;
			s->off_at = us / 1000;
			if (s->first_off < 0)
				s->first_off = s->off_at;
		}
		if (s->r.bias_on && s->r.state != RS_PROBE && s->r.state != RS_REMOTE)
			s->outside++;
		for (i = 0; i < o.nkeys && s->nev < 256; i++) {
			s->ev[s->nev].code = o.keys[i].code;
			s->ev[s->nev].value = o.keys[i].value;
			s->ev[s->nev].ms = us / 1000;
			s->nev++;
		}
		if (o.plug_low && s->nplug < 16)
			s->plug_low_ms[s->nplug++] = us / 1000;
		if (o.sw_neg)
			s->sw_negs++;
		visit(s);
		next = o.next;
		if (next == s->t) {
			if (++same > 20) {
				printf("FAIL spin at %lld ms in state %d\n", us / 1000, s->r.state);
				failed++;
				return;
			}
		} else {
			same = 0;
		}
		s->el += next - s->t;
		s->t = next;
	}
}

static int src_fix(struct sim *s, int what, long long us)
{
	int i = fix_at(s->fx, (int)(us + s->fx_off));

	return what == 0 ? s->fx->sw[i] : what == 1 ? s->fx->ch1[i] : s->fx->ch2[i];
}

static int src_unplugged(struct sim *s, int what, long long us)
{
	return 0;
}

static int src_three_pole(struct sim *s, int what, long long us)
{
	return what == 0 ? 1 : what == 1 ? IN1 : 0;
}

static int src_remote(struct sim *s, int what, long long us)
{
	return what == 0 ? 1 : what == 1 ? IN1 : IDLE;
}

static int src_open_line(struct sim *s, int what, long long us)
{
	return what == 0 ? 1 : what == 1 ? IN1 : 3270;
}

static int src_dead(struct sim *s, int what, long long us)
{
	if (what == 0)
		return s->p[0];
	return -16;
}

struct press {
	int at, len, mv;
};

static const struct press *presses;
static int npresses;

static int press_mv(int ms)
{
	int i;

	for (i = 0; i < npresses; i++)
		if (ms >= presses[i].at && ms < presses[i].at + presses[i].len)
			return presses[i].mv;
	return IDLE;
}

static int rc_ch1(int ms, int at, int len_us)
{
	double t = ms - at, v;

	if (at < 0 || t < 0)
		return IN1;
	if (t * 1000 < len_us)
		return (int)(3270 * exp(-t / 10.5));
	v = 3270 * exp(-(len_us / 1000.0) / 10.5);
	t -= len_us / 1000.0;
	return (int)(3270 - (3270 - v) * exp(-t / 200.0));
}

static int breaks[8], nbreaks, break_us, glitch_at = -1;

static int src_presses(struct sim *s, int what, long long us)
{
	int ms = us / 1000, i, v = IN1, b;

	if (what == 0)
		return 1;
	if (what == 2)
		return press_mv(ms);
	if (glitch_at >= 0 && us >= glitch_at * 1000 - 2000 && us < glitch_at * 1000 + 3000)
		return 2500;
	for (i = 0; i < nbreaks; i++) {
		b = rc_ch1(ms, breaks[i], break_us);
		if (b < v)
			v = b;
	}
	return v;
}

static void run_presses(struct sim *s, const struct press *p, int n, int until)
{
	presses = p;
	npresses = n;
	nbreaks = 0;
	sim_init(s, 0, src_presses);
	sim_run(s, 10);
	force(s, RS_REMOTE);
	sim_run(s, until);
}

static int keys_are(const struct sim *s, const int *want, int n)
{
	int i;

	if (s->nev != n)
		return 0;
	for (i = 0; i < n; i++)
		if (s->ev[i].code != want[2 * i] || s->ev[i].value != want[2 * i + 1])
			return 0;
	return 1;
}

struct core {
	int use, excl, open, hw, adc, fail_step, off_fails, stuck, is_fails;
	int step, err, loaded, load_on;
};

static int c_sw(void *x)
{
	return ((struct core *)x)->fail_step == 8 ? -ENOENT : 0;
}

static int c_adc_on(void *x)
{
	((struct core *)x)->adc++;
	return 0;
}

static void c_adc_off(void *x)
{
	((struct core *)x)->adc--;
}

static int c_get(void *x)
{
	struct core *c = x;

	if (c->fail_step == 2)
		return -ENODEV;
	if (c->open)
		return -EBUSY;
	c->open = 1;
	c->excl = 1;
	if (c->hw)
		c->use = 1;
	return 0;
}

static void c_put(void *x)
{
	struct core *c = x;

	c->open = 0;
	c->excl = 0;
}

static int c_is_on(void *x)
{
	struct core *c = x;

	if (c->fail_step == 3)
		return -EIO;
	if (c->is_fails) {
		c->is_fails--;
		return -EIO;
	}
	return c->hw;
}

static int c_off(void *x)
{
	struct core *c = x;

	if (c->off_fails) {
		c->off_fails--;
		return -EIO;
	}
	if (c->use <= 0)
		return -EIO;
	c->use--;
	if (!c->use && !c->stuck)
		c->hw = 0;
	return 0;
}

static int c_input_add(void *x)
{
	return ((struct core *)x)->fail_step == 5 ? -ENOMEM : 0;
}

static void c_none(void *x)
{
}

static int c_group_add(void *x)
{
	return ((struct core *)x)->fail_step == 6 ? -EEXIST : 0;
}

static int c_thread(void *x)
{
	return ((struct core *)x)->fail_step == 7 ? -EINTR : 0;
}

static void c_fail(void *x, int step, int err)
{
	((struct core *)x)->step = step;
	((struct core *)x)->err = err;
}

static void c_load(void *x, int on)
{
	((struct core *)x)->loaded = 1;
	((struct core *)x)->load_on = on;
}

static int core_probe(struct core *c, int *at_load, unsigned int *rail_err)
{
	struct remote_ops op = {
		.ctx = c,
		.sw = c_sw,
		.adc_on = c_adc_on,
		.adc_off = c_adc_off,
		.get = c_get,
		.put = c_put,
		.is_on = c_is_on,
		.off = c_off,
		.input_add = c_input_add,
		.input_del = c_none,
		.group_add = c_group_add,
		.group_del = c_none,
		.thread = c_thread,
		.fail = c_fail,
		.load = c_load,
	};

	return remote_probe(&op, at_load, rail_err);
}

static void h1(void)
{
	struct sim s;

	sim_init(&s, 0, src_unplugged);
	sim_run(&s, 10000);
	CHECK(s.r.state == RS_UNPLUGGED, "H1 state %d", s.r.state);
	CHECK(s.pulses == 0, "H1 pulses %d", s.pulses);
	CHECK(s.nch2 == 0, "H1 ch2 reads %d", s.nch2);
	CHECK(s.nch1 <= 51, "H1 ch1 reads %d in 10 s", s.nch1);
}

static void h2_h3(void)
{
	struct core c = { .hw = 1 };
	struct sim s;
	int at = -1, e;
	unsigned int rail_err = 0;

	e = core_probe(&c, &at, &rail_err);
	CHECK(!e, "H2 probe %d", e);
	CHECK(at == 1 && c.loaded && c.load_on, "H2 rail at load %d", at);
	CHECK(!c.hw && !c.use && c.excl, "H2 hw %d use %d excl %d", c.hw, c.use, c.excl);
	sim_init(&s, 0, src_unplugged);
	sim_run(&s, 3000);
	CHECK(!s.r.bias_on && !s.pulses, "H2 bias after load %d %d", s.r.bias_on, s.pulses);

	memset(&c, 0, sizeof(c));
	c.hw = 1;
	e = core_probe(&c, &at, &rail_err);
	CHECK(!e && at == 1 && !c.hw, "H3 probe %d at %d hw %d", e, at, c.hw);
	sim_init(&s, 0, src_three_pole);
	sim_run(&s, 3000);
	CHECK(s.pulses == 1 && s.r.state == RS_NONE && !s.r.bias_on, "H3 pulses %d state %d", s.pulses, s.r.state);
	CHECK(rail_err == 0, "H3 rail_err %u", rail_err);

	memset(&c, 0, sizeof(c));
	e = core_probe(&c, &at, &rail_err);
	CHECK(!e && at == 0 && !c.hw && !c.use, "H2 off at load: no pulse, %d %d %d", e, c.hw, c.use);
}

static void h4(unsigned int t0, int *pulses, int *on, int *state)
{
	struct sim s;

	sim_init(&s, t0, src_fix);
	s.fx = fix_load("t4");
	sim_run(&s, 2700);
	*pulses = s.pulses;
	*on = s.on_ms;
	*state = s.r.state;
	CHECK(s.r.state == RS_NONE, "H4 state %d", s.r.state);
	CHECK(s.pulses == 1, "H4 pulses %d", s.pulses);
	CHECK(s.on_ms >= 290 && s.on_ms <= 330, "H4 bias on %d ms", s.on_ms);
	CHECK(s.pulse_ms[0] >= 300 && s.pulse_ms[0] <= 360, "H4 pulse at %d ms", s.pulse_ms[0]);
	CHECK(s.r.probes == 1 && !s.r.retries, "H4 probes %u retries %u", s.r.probes, s.r.retries);
	CHECK(!s.nev && !s.outside, "H4 keys %d outside %d", s.nev, s.outside);
}

static int src_h5a(struct sim *s, int what, long long us)
{
	if (what == 0)
		return 1;
	if (what == 1)
		return IN1;
	return s->p[1]++ % 2 ? -16 : IDLE;
}

static int src_h5b(struct sim *s, int what, long long us)
{
	if (what == 0)
		return 1;
	if (what == 1)
		return IN1;
	return s->p[1]++ % 4 ? -16 : IDLE;
}

static void h5(void)
{
	struct sim s;

	sim_init(&s, 0, src_h5a);
	sim_run(&s, 1500);
	CHECK(s.r.state == RS_REMOTE, "H5 negative reads ignored: state %d", s.r.state);
	sim_init(&s, 0, src_h5b);
	sim_run(&s, 3000);
	CHECK(s.r.state == RS_NONE, "H5 short reads: state %d", s.r.state);
	CHECK(s.r.retries == 1 && s.r.probes == 2, "H5 retries %u probes %u", s.r.retries, s.r.probes);
	CHECK(s.pulses == 2 && !s.r.bias_on, "H5 pulses %d", s.pulses);
	CHECK(s.pulses == 2 && s.pulse_ms[1] - s.pulse_ms[0] >= 300 + 300, "H5 retry gap %d", s.pulse_ms[1] - s.pulse_ms[0]);
}

static void h6(void)
{
	struct sim s;

	sim_init(&s, 0, src_open_line);
	sim_run(&s, 2000);
	CHECK(s.r.state == RS_NONE && !s.r.bias_on, "H6 state %d", s.r.state);
}

static void h7_h26(void)
{
	static const struct press stuck[] = { { 200, 6000, 0 } };
	static const struct press hold[] = { { 200, 4900, 0 } };
	static const int want7[] = { RK_FF, 1, RK_FF, 0 };
	struct sim s;

	run_presses(&s, stuck, 1, 8000);
	CHECK(s.r.state == RS_NONE && !s.r.bias_on, "H7 state %d bias %d", s.r.state, s.r.bias_on);
	CHECK(keys_are(&s, want7, 2), "H7 keys %d", s.nev);
	CHECK(s.nev == 2 && s.ev[1].ms >= 200 + 5000 && s.ev[1].ms <= 200 + 5100, "H7 release at %d", s.nev == 2 ? s.ev[1].ms : -1);

	run_presses(&s, hold, 1, 7000);
	CHECK(s.r.state == RS_REMOTE && s.r.bias_on, "H26 state %d", s.r.state);
	CHECK(keys_are(&s, want7, 2), "H26 keys %d", s.nev);
	CHECK(s.nev == 2 && s.ev[0].ms >= 700 && s.ev[0].ms <= 730, "H26 down at %d", s.nev ? s.ev[0].ms : -1);
	CHECK(s.nev == 2 && s.ev[1].ms >= 5100 && s.ev[1].ms <= 5120, "H26 up at %d", s.nev == 2 ? s.ev[1].ms : -1);
}

static void h8_h19(const char *name)
{
	struct sim s;
	const struct fix *f = fix_load(name);
	int start, end = f->t[f->n - 1] / 1000, cut, i;

	for (i = 0; i < 2; i++) {
		sim_init(&s, 0, src_fix);
		s.fx = f;
		start = i == 0 ? f->ch1out / 1000 - 250 : (f->ch2rise >= 0 ? f->ch2rise : f->ch1out) / 1000;
		s.fx_off = start * 1000;
		force(&s, i == 0 ? RS_PROBE : RS_REMOTE);
		sim_run(&s, end - start);
		cut = s.first_off + start;
		CHECK(cut <= f->ch1out / 1000 + 30, "H8 %s %s: bias off at %d, ch1 out at %d",
		      name, i ? "remote" : "probe", cut, f->ch1out / 1000);
		CHECK(visited(&s, RS_UNPLUGGED), "H8 %s %s: no UNPLUGGED, state %d", name, i ? "remote" : "probe",
		      s.r.state);
		CHECK(!s.nev, "H19 %s %s: %d key events, first %d", name, i ? "remote" : "probe", s.nev,
		      s.nev ? s.ev[0].code : 0);
		CHECK(!s.outside, "H8 %s outside %d", name, s.outside);
	}
}

static int src_h9(struct sim *s, int what, long long us)
{
	int ms = us / 1000;

	if (what == 0)
		return (ms >= 100 && ms < 140) || (ms >= 1500 && ms < 1540) ? 0 : 1;
	return what == 1 ? IN1 : 0;
}

static int src_neg(struct sim *s, int what, long long us)
{
	return what == 0 ? -1 : what == 1 ? IN1 : 0;
}

static void h9(void)
{
	struct sim s;

	sim_init(&s, 0, src_h9);
	sim_run(&s, 3000);
	CHECK(s.r.state == RS_NONE, "H9 single 0: state %d", s.r.state);
	CHECK(s.nvisit >= 2 && !visited(&s, RS_UNPLUGGED), "H9 single 0 was an unplug");
	sim_init(&s, 0, src_neg);
	sim_run(&s, 3000);
	CHECK(s.r.state == RS_UNPLUGGED && !s.pulses, "H9 switch -1: state %d", s.r.state);
	CHECK(s.sw_negs == 1, "H9 switch -1 logged %d", s.sw_negs);
}

static int src_h10a(struct sim *s, int what, long long us)
{
	int ms = us / 1000;

	if (what == 0)
		return 0;
	return what == 1 ? (ms >= 500 && ms < 1700 ? 1500 : 0) : 0;
}

static int src_h10b(struct sim *s, int what, long long us)
{
	int ms = us / 1000;
	double v;

	if (what == 2)
		return 0;
	if (ms < 500)
		return what == 0 ? 0 : 0;
	v = 3270 * (1 - exp(-(ms - 500) / 200.0));
	if (what == 0)
		return ms >= 900;
	return (int)v;
}

static void h10(void)
{
	struct sim s;

	sim_init(&s, 0, src_h10a);
	sim_run(&s, 4000);
	CHECK(s.r.plug_low == 1 && s.nplug == 1, "H10 plug_low %u", s.r.plug_low);
	CHECK(!s.pulses, "H10 bias pulses %d", s.pulses);
	sim_init(&s, 0, src_h10b);
	sim_run(&s, 4000);
	CHECK(s.r.plug_low == 0, "H10 recharge plug_low %u", s.r.plug_low);
}

static int src_h11(struct sim *s, int what, long long us)
{
	int ms = us / 1000;

	if (what == 0)
		return 1;
	if (ms >= 1000 && ms < 3000)
		return -16;
	return what == 1 ? IN1 : IDLE;
}

static void h11(void)
{
	struct sim s;
	int a, b;

	sim_init(&s, 0, src_h11);
	sim_run(&s, 10);
	force(&s, RS_REMOTE);
	sim_run(&s, 1100);
	a = s.nch1;
	sim_run(&s, 2900);
	b = s.nch1;
	CHECK(b - a <= 10, "H11 back off reads %d in 1.8 s", b - a);
	CHECK(s.r.backoffs == 1, "H11 backoffs %u", s.r.backoffs);
	sim_run(&s, 3100);
	a = s.nch1;
	sim_run(&s, 3500);
	CHECK(s.nch1 - a >= 35, "H11 resume reads %d in 400 ms", s.nch1 - a);
	CHECK(s.r.state == RS_REMOTE, "H11 state %d", s.r.state);
}

static void h12(void)
{
	struct sim s;

	sim_init(&s, 0, src_three_pole);
	sim_run(&s, 2000);
	s.req = 0;
	sim_run(&s, 2010);
	CHECK(s.r.state == RS_OFF && !s.r.bias_on, "H12 off: state %d", s.r.state);
	s.p[2] = s.nch1 + s.nch2 + s.nsw;
	sim_run(&s, 3000);
	CHECK(s.nch1 + s.nch2 + s.nsw == s.p[2], "H12 reads while off %d", s.nch1 + s.nch2 + s.nsw - s.p[2]);
	s.req = 1;
	sim_run(&s, 5000);
	CHECK(s.r.probes == 2 && s.pulses == 2, "H12 fresh probe: probes %u pulses %d", s.r.probes, s.pulses);
	CHECK(s.r.state == RS_NONE, "H12 state %d", s.r.state);
}

static void h13(void)
{
	static const struct press one[] = { { 200, 100, 0 } };
	static const struct press two[] = { { 200, 100, 0 }, { 400, 100, 0 } };
	static const struct press three[] = { { 200, 100, 0 }, { 400, 100, 0 }, { 600, 100, 0 } };
	static const struct press four[] = { { 200, 100, 0 }, { 400, 100, 0 }, { 600, 100, 0 }, { 800, 100, 0 } };
	static const struct press hold[] = { { 200, 1000, 0 } };
	static const struct press rew[] = { { 200, 100, 0 }, { 400, 1000, 0 } };
	static const struct press hold3[] = { { 200, 100, 0 }, { 400, 100, 0 }, { 600, 1000, 0 } };
	static const struct press up[] = { { 200, 100, 150 } };
	static const struct press down[] = { { 200, 100, 450 } };
	static const struct press rep[] = { { 200, 2500, 0 } };
	static const int k1[] = { RK_PLAY, 1, RK_PLAY, 0 };
	static const int k2[] = { RK_NEXT, 1, RK_NEXT, 0 };
	static const int k3[] = { RK_PREV, 1, RK_PREV, 0 };
	static const int kff[] = { RK_FF, 1, RK_FF, 0 };
	static const int krew[] = { RK_REW, 1, RK_REW, 0 };
	static const int kup[] = { RK_VOLUP, 1, RK_VOLUP, 0 };
	static const int kdown[] = { RK_VOLDOWN, 1, RK_VOLDOWN, 0 };
	struct sim s;

	run_presses(&s, one, 1, 2000);
	CHECK(keys_are(&s, k1, 2), "H13 one click: %d events", s.nev);
	CHECK(s.nev == 2 && s.ev[0].ms >= 300 + 500 && s.ev[0].ms <= 300 + 530, "H13 one click at %d", s.nev ? s.ev[0].ms : -1);
	run_presses(&s, two, 2, 2000);
	CHECK(keys_are(&s, k2, 2), "H13 two clicks: %d events", s.nev);
	run_presses(&s, three, 3, 2500);
	CHECK(keys_are(&s, k3, 2), "H13 three clicks: %d events", s.nev);
	run_presses(&s, four, 4, 3000);
	CHECK(s.nev == 0, "H13 four clicks: %d events", s.nev);
	run_presses(&s, hold, 1, 2500);
	CHECK(keys_are(&s, kff, 2), "H13 hold: %d events", s.nev);
	CHECK(s.nev == 2 && s.ev[1].ms >= 1200 && s.ev[1].ms <= 1220, "H13 hold up at %d", s.nev == 2 ? s.ev[1].ms : -1);
	run_presses(&s, rew, 2, 3000);
	CHECK(keys_are(&s, krew, 2), "H13 click and hold: %d events", s.nev);
	run_presses(&s, hold3, 3, 3000);
	CHECK(s.nev == 0, "H13 three clicks and hold: %d events", s.nev);
	run_presses(&s, up, 1, 2000);
	CHECK(keys_are(&s, kup, 2), "H13 volume up: %d events", s.nev);
	CHECK(s.nev == 2 && s.ev[0].ms >= 300 + 10 && s.ev[0].ms <= 300 + 30, "H13 volume up at %d, 20 ms after the release",
	      s.nev ? s.ev[0].ms : -1);
	run_presses(&s, down, 1, 2000);
	CHECK(keys_are(&s, kdown, 2), "H13 volume down: %d events", s.nev);
	glitch_at = 250;
	run_presses(&s, one, 1, 2000);
	glitch_at = -1;
	CHECK(s.nev == 0 && s.r.state == RS_REMOTE && !s.r.rechecks, "H13 a click with one ch1 read out of range: %d events, state %d",
	      s.nev, s.r.state);
	glitch_at = 1100;
	run_presses(&s, one, 1, 2500);
	glitch_at = -1;
	CHECK(keys_are(&s, k1, 2), "H13 a ch1 read out of range after the click end: %d events", s.nev);
	run_presses(&s, rep, 1, 4000);
	CHECK(keys_are(&s, kff, 2), "H13 a long hold sends one down and one up: %d events", s.nev);
	CHECK(s.r.state == RS_REMOTE, "H13 state %d", s.r.state);
}

static int count_visits(const struct sim *s, int st)
{
	int i, n = 0;

	for (i = 0; i < s->nvisit; i++)
		n += s->visits[i][0] == st;
	return n;
}

static void h14(const char *name)
{
	struct sim s;
	const struct fix *f = fix_load(name);

	sim_init(&s, 0, src_fix);
	s.fx = f;
	sim_run(&s, f->t[f->n - 1] / 1000);
	CHECK(s.pulses == count_visits(&s, RS_SEATED), "H14 %s pulses %d for %d seats", name, s.pulses,
	      count_visits(&s, RS_SEATED));
	CHECK(!visited(&s, RS_REMOTE) && visited(&s, RS_UNPLUGGED) && !s.r.bias_on, "H14 %s state %d", name,
	      s.r.state);
	CHECK(!s.nev && !s.outside, "H14 %s keys %d outside %d", name, s.nev, s.outside);
}

static void h14_t1(void)
{
	struct sim s;
	const struct fix *f = fix_load("t1");

	sim_init(&s, 0, src_fix);
	s.fx = f;
	sim_run(&s, f->t[f->n - 1] / 1000);
	CHECK(s.r.state == RS_NONE && s.pulses == 1 && !s.r.bias_on, "H14 t1 state %d pulses %d", s.r.state, s.pulses);
}

static void h15_window(unsigned int t0)
{
	struct sim s;
	int i;

	presses = NULL;
	npresses = 0;
	nbreaks = 4;
	for (i = 0; i < 3; i++)
		breaks[i] = 5000 + i * 10000;
	breaks[3] = 25000 + 40 * 60000;
	break_us = 5000;
	sim_init(&s, t0, src_presses);
	sim_run(&s, 10);
	force(&s, RS_REMOTE);
	sim_run(&s, breaks[3] - 1000);
	CHECK(s.r.rechecks == 3 && s.r.state == RS_REMOTE, "H15 window at t0 %u: rechecks %u state %d before the fourth",
	      t0, s.r.rechecks, s.r.state);
	sim_run(&s, breaks[3] + 3000);
	CHECK(s.r.rechecks == 4 && s.r.state == RS_REMOTE, "H15 window at t0 %u: a fourth break 40 min later: rechecks %u state %d",
	      t0, s.r.rechecks, s.r.state);
}

static void h15(void)
{
	h15_window(0);
	h15_window(0xffffffffu - 10000000u);
	int p0, o0, s0, p1, o1, s1;
	static const struct press one[] = { { 200, 100, 0 } };
	struct sim a, b;
	int i, same = 1;

	h4(0, &p0, &o0, &s0);
	h4(0xffffffffu - 1500000u, &p1, &o1, &s1);
	CHECK(p0 == p1 && o0 == o1 && s0 == s1, "H15 t4 near 2^32: %d %d %d against %d %d %d", p1, o1, s1, p0, o0, s0);
	presses = one;
	npresses = 1;
	nbreaks = 0;
	sim_init(&a, 0, src_presses);
	sim_run(&a, 10);
	force(&a, RS_REMOTE);
	sim_run(&a, 2000);
	sim_init(&b, 0xffffffffu - 500000u, src_presses);
	sim_run(&b, 10);
	force(&b, RS_REMOTE);
	sim_run(&b, 2000);
	if (a.nev != b.nev)
		same = 0;
	for (i = 0; same && i < a.nev; i++)
		if (a.ev[i].code != b.ev[i].code || a.ev[i].ms != b.ev[i].ms)
			same = 0;
	CHECK(same && a.nev == 2, "H15 click near 2^32: %d events against %d", b.nev, a.nev);
}

static void core_case(int step, int hw, int off_fails, int stuck, const char *what)
{
	struct core c = { .hw = hw, .fail_step = step, .off_fails = off_fails, .stuck = stuck };
	int at = -1, e, want = step ? step : 4;
	unsigned int rail_err = 0;

	e = core_probe(&c, &at, &rail_err);
	CHECK(e < 0, "%s: probe returned %d", what, e);
	CHECK(c.step == want, "%s: logged step %d", what, c.step);
	CHECK(c.err == e, "%s: logged error %d, returned %d", what, c.err, e);
	CHECK(!c.excl && !c.open, "%s: exclusive %d", what, c.excl);
	CHECK(c.adc == 0, "%s: adc count %d", what, c.adc);
	if (off_fails >= 3) {
		CHECK(c.use == 1 && rail_err == 1, "%s: use %d rail_err %u", what, c.use, rail_err);
	} else if (stuck) {
		CHECK(c.use == 0 && rail_err == 1, "%s: use %d rail_err %u", what, c.use, rail_err);
	} else if (step == 3) {
		CHECK(c.use == hw && c.hw == hw, "%s: use %d hw %d as found", what, c.use, c.hw);
	} else {
		CHECK(c.use == 0 && c.hw == 0, "%s: use %d hw %d", what, c.use, c.hw);
	}
}

static void h16(void)
{
	char what[64];
	int step, hw;

	for (step = 3; step <= 7; step++)
		for (hw = 1; hw >= 0 && step != 4; hw--) {
			snprintf(what, sizeof(what), "H16a step %d rail %s", step, hw ? "on" : "off");
			core_case(step, hw, 0, 0, what);
		}
	core_case(0, 1, 0, 1, "H16a step 4 read back on");
	core_case(0, 1, 3, 0, "H16b three failed disables");
	{
		struct core c = { .hw = 1, .off_fails = 2 };
		int at, e;
		unsigned int rail_err = 0;

		e = core_probe(&c, &at, &rail_err);
		CHECK(!e && !c.hw && !c.use && !rail_err, "H16 two failed disables then one: %d %d %d", e, c.hw, c.use);
	}
	{
		struct core c = { .hw = 1, .is_fails = 2 };
		int at = -1, e;
		unsigned int rail_err = 0;

		e = core_probe(&c, &at, &rail_err);
		CHECK(!e && at == 1 && !c.hw && !c.use, "H16 two failed rail reads then one: %d at %d hw %d", e, at, c.hw);
	}
	{
		struct core c = { .fail_step = 2 };
		int at, e;
		unsigned int rail_err = 0;

		e = core_probe(&c, &at, &rail_err);
		CHECK(e == -ENODEV && c.step == 2 && !c.adc, "H16 get failure: %d step %d adc %d", e, c.step, c.adc);
		c.fail_step = 0;
		c.open = 1;
		e = core_probe(&c, &at, &rail_err);
		CHECK(e == -EBUSY && c.step == 2 && !c.adc, "H16 a second consumer: %d", e);
	}
}

static void h17(void)
{
	struct sim s;

	sim_init(&s, 0, src_remote);
	s.fail_on = 1;
	sim_run(&s, 2000);
	CHECK(s.r.state == RS_NONE && !s.r.bias_on, "H17 enable failure: state %d bias %d", s.r.state, s.r.bias_on);
	CHECK(s.r.rail_err == 1, "H17 enable failure rail_err %u", s.r.rail_err);
	sim_init(&s, 0, src_three_pole);
	s.fail_off = 1;
	sim_run(&s, 2000);
	CHECK(s.r.state == RS_NONE && !s.r.bias_on, "H17 one disable failure: state %d bias %d", s.r.state, s.r.bias_on);
	CHECK(s.r.rail_err == 1 && s.rail_logs == 1, "H17 one disable failure: rail_err %u logs %d", s.r.rail_err, s.rail_logs);
	sim_init(&s, 0, src_three_pole);
	s.fail_off = 3;
	sim_run(&s, 2000);
	CHECK(!s.r.bias_on && s.r.rail_err == 3 && s.rail_logs == 1, "H17 three passes: bias %d rail_err %u logs %d",
	      s.r.bias_on, s.r.rail_err, s.rail_logs);
	sim_init(&s, 0, src_three_pole);
	s.fail_off = 12;
	sim_run(&s, 6000);
	CHECK(!s.r.bias_on && s.r.rail_err == 12 && s.rail_logs == 2, "H17 twelve: bias %d rail_err %u logs %d",
	      s.r.bias_on, s.r.rail_err, s.rail_logs);
}

static int src_h18(struct sim *s, int what, long long us)
{
	int ms = us / 1000;

	if (what == 0)
		return ms < 1250 ? 1 : 0;
	if (what == 1)
		return ms < 1050 ? IN1 : 0;
	return ms < 1000 ? IDLE : 0;
}

static void h18(void)
{
	struct sim s;

	sim_init(&s, 0, src_h18);
	sim_run(&s, 10);
	force(&s, RS_REMOTE);
	sim_run(&s, 3000);
	CHECK(!s.nev, "H18 key events %d", s.nev);
	CHECK(visited(&s, RS_RECHECK) && s.r.state == RS_UNPLUGGED && !s.r.bias_on, "H18 state %d", s.r.state);
}

static void h20(void)
{
	struct sim s;

	sim_init(&s, 0, src_remote);
	sim_run(&s, 350);
	CHECK(s.r.state == RS_PROBE, "H20 not probing at 350 ms: %d", s.r.state);
	s.req = 0;
	s.t = s.t0 + 350000;
	s.el = 350000;
	sim_run(&s, 3000);
	CHECK(s.r.state == RS_OFF && !s.r.bias_on, "H20 state %d", s.r.state);
	CHECK(!visited(&s, RS_REMOTE), "H20 went to REMOTE");
	CHECK(s.pulses == 1 && s.off_at == 350, "H20 bias off at %d", s.off_at);
}

static int src_h21(struct sim *s, int what, long long us)
{
	int ms = us / 1000, end = s->p[3];

	if (what == 2)
		return 0;
	if (what == 0)
		return ms >= end + 200;
	if (ms < 200)
		return 0;
	if (ms < end)
		return 600 + (ms - 200) * 2100 / (end - 200) + ((ms / 10) % 3 - 1) * 80;
	return IN1;
}

static void h21(void)
{
	struct sim s;

	sim_init(&s, 0, src_h21);
	s.p[3] = 3200;
	sim_run(&s, 6000);
	CHECK(s.nplug == 1 && s.plug_low_ms[0] >= 200 + 1000, "H21 plug_low %d at %d", s.nplug, s.nplug ? s.plug_low_ms[0] : -1);
	CHECK(!s.outside && s.pulses == 1 && s.r.state == RS_NONE, "H21 outside %d pulses %d state %d", s.outside,
	      s.pulses, s.r.state);
	sim_init(&s, 0, src_h21);
	s.p[3] = 1100;
	sim_run(&s, 4000);
	CHECK(s.nplug == 0, "H21 short dither plug_low %d", s.nplug);
}

static int src_h22(struct sim *s, int what, long long us)
{
	int ms = us / 1000;

	if (what == 0)
		return ms < 2000 || ms >= 2200;
	if (what == 1)
		return ms < 2000 || ms >= 2200 ? IN1 : 0;
	return ms < 2000 ? 0 : IDLE;
}

static void h22(void)
{
	struct sim s;

	sim_init(&s, 0, src_h22);
	sim_run(&s, 5000);
	CHECK(s.r.state == RS_NONE && s.r.probes == 1 && s.pulses == 1, "H22 state %d probes %u", s.r.state, s.r.probes);
}

static void h23(void)
{
	static const int lens[] = { 2000, 3000, 5000 };
	static const struct press press[] = { { 1000, 150, 0 } };
	static const struct press held[] = { { 1000, 800, 0 } };
	struct sim s;
	int i;

	for (i = 0; i < 3; i++) {
		presses = press;
		npresses = 0;
		nbreaks = 1;
		breaks[0] = 1000;
		break_us = lens[i];
		sim_init(&s, 0, src_presses);
		sim_run(&s, 10);
		force(&s, RS_REMOTE);
		sim_run(&s, 4000);
		CHECK(visited(&s, RS_RECHECK) && s.r.rechecks == 1 && s.r.state == RS_REMOTE,
		      "H23 %d us break: rechecks %u state %d", lens[i], s.r.rechecks, s.r.state);
		CHECK(!s.nev && !s.outside, "H23 %d us break: keys %d", lens[i], s.nev);
	}
	presses = press;
	npresses = 1;
	nbreaks = 1;
	breaks[0] = 1020;
	break_us = 3000;
	sim_init(&s, 0, src_presses);
	sim_run(&s, 10);
	force(&s, RS_REMOTE);
	sim_run(&s, 4000);
	CHECK(!s.nev && s.r.state == RS_REMOTE && s.r.rechecks == 1, "H23 dipped press: keys %d state %d rechecks %u",
	      s.nev, s.r.state, s.r.rechecks);
	presses = held;
	npresses = 1;
	sim_init(&s, 0, src_presses);
	sim_run(&s, 10);
	force(&s, RS_REMOTE);
	sim_run(&s, 5000);
	CHECK(!s.nev && s.r.state == RS_REMOTE && !visited(&s, RS_NONE), "H23 held press: keys %d state %d", s.nev,
	      s.r.state);
	CHECK(s.r.rechecks == 2, "H23 held press: rechecks %u", s.r.rechecks);
}

static void h24(void)
{
	struct sim s;
	int a;

	sim_init(&s, 0, src_dead);
	s.p[0] = 0;
	sim_run(&s, 10000);
	CHECK(s.nch1 + s.nch2 <= 55, "H24 unplugged: %d reads in 10 s", s.nch1 + s.nch2);
	CHECK(s.passes <= 10000 / 50 + 60, "H24 unplugged: %d passes", s.passes);
	sim_init(&s, 0, src_dead);
	s.p[0] = 1;
	sim_run(&s, 10000);
	CHECK(s.r.state == RS_NONE && s.nch1 + s.nch2 <= 30, "H24 seated: state %d reads %d", s.r.state,
	      s.nch1 + s.nch2);
	sim_init(&s, 0, src_dead);
	s.p[0] = 1;
	sim_run(&s, 10);
	force(&s, RS_REMOTE);
	sim_run(&s, 1000);
	a = s.nch1 + s.nch2;
	sim_run(&s, 11000);
	CHECK(s.nch1 + s.nch2 - a <= 51, "H24 remote: %d reads in 10 s", s.nch1 + s.nch2 - a);
}

static void h25(int spread)
{
	struct sim s;
	int i;

	presses = NULL;
	npresses = 0;
	nbreaks = 4;
	for (i = 0; i < 4; i++)
		breaks[i] = 5000 + i * (spread ? 65000 : 10000);
	break_us = 5000;
	sim_init(&s, 0, src_presses);
	sim_run(&s, 10);
	force(&s, RS_REMOTE);
	sim_run(&s, breaks[3] + 3000);
	if (spread) {
		CHECK(s.r.rechecks == 4 && s.r.state == RS_REMOTE, "H25 spread: rechecks %u state %d", s.r.rechecks,
		      s.r.state);
	} else {
		CHECK(s.r.rechecks == 3 && s.r.state == RS_NONE, "H25 in 60 s: rechecks %u state %d", s.r.rechecks,
		      s.r.state);
	}
	CHECK(!s.nev, "H25 keys %d", s.nev);
}

static int src_h27(struct sim *s, int what, long long us)
{
	int ms = us / 1000;

	if (what == 0)
		return 1;
	if (what == 2)
		return 0;
	if (s->r.state == RS_PROBE && s->p[4] != (int)s->r.t_enter) {
		s->p[4] = (int)s->r.t_enter;
		s->p[5] = (int)(s->r.t_enter - s->t0) / 1000 + 250;
	}
	return rc_ch1(ms, s->p[5] ? s->p[5] : -1, 5000);
}

static void h27(void)
{
	struct sim s;

	sim_init(&s, 0, src_h27);
	s.p[4] = -1;
	sim_run(&s, 60000);
	CHECK(s.pulses == 4 && s.r.state == RS_NONE, "H27 pulses %d state %d", s.pulses, s.r.state);
	CHECK(s.pulse_gap_min > 300, "H27 a pulse %d ms after an out of range ch1", s.pulse_gap_min);
	CHECK(!s.outside, "H27 bias outside a probe %d", s.outside);
}

static void h28(void)
{
	struct remote_param r1 = { { 0, 50, 350 }, { 10, 250, 550 }, 10, 500, 200, 500, 2800, 3300, 600, 3000, 500, 2800, 0, 1 };
	struct remote_param v1 = { { 0, 100, 400 }, { 10, 300, 600 }, 50, 500, 200, 500, 0, 3300, 0, 3300, 0, 0, 1, 0 };
	struct remote_param p;
	struct remote_cfg c;
	int hw, e, at;
	unsigned int rail_err;

	CHECK(!remote_config(&c, &r1) && c.key_min[0] == 0 && c.key_max[0] == 10 && c.key_min[1] == 50 &&
	      c.key_max[1] == 250 && c.key_min[2] == 350 && c.key_max[2] == 550 && c.poll_ms == 10 &&
	      c.hold_ms == 500 && c.repeat_ms == 200 && c.reset_ms == 500 && c.ch1_min == 2800 && c.ch1_max == 3300 &&
	      c.remote_min == 600 && c.remote_max == 3000 && c.band_min == 500 && c.band_max == 2800 && !c.stock_keys,
	      "H28 R1 values");
	CHECK(!remote_config(&c, &v1) && c.key_min[1] == 100 && c.key_max[1] == 300 && c.key_min[2] == 400 &&
	      c.key_max[2] == 600 && c.poll_ms == 50 && c.ch1_min == 0 && c.ch1_max == 3300 && c.remote_min == 0 &&
	      c.remote_max == 3300 && c.band_min == 0 && c.band_max == 0 && c.stock_keys == 1, "H28 V1 values");
	p = r1;
	p.sense_min = p.sense_max = -1;
	CHECK(remote_config(&c, &p) == -EINVAL, "H28 no sense window");
	p = r1;
	p.sense_max = 2800;
	CHECK(remote_config(&c, &p) == -EINVAL, "H28 empty sense window");
	p = r1;
	p.remote_min = p.remote_max = -1;
	CHECK(remote_config(&c, &p) == -EINVAL, "H28 no remote window");
	p = r1;
	p.band_min = p.band_max = -1;
	CHECK(remote_config(&c, &p) == -EINVAL, "H28 no band window");
	p = r1;
	p.band_max = 400;
	CHECK(remote_config(&c, &p) == -EINVAL, "H28 band max under its min");
	p = r1;
	p.stock_keys = -1;
	CHECK(remote_config(&c, &p) == -EINVAL, "H28 no key timing");
	p = r1;
	p.stock_keys = 2;
	CHECK(remote_config(&c, &p) == -EINVAL, "H28 key timing 2");
	CHECK(!remote_config(&c, &v1) && !c.start_on && !remote_config(&c, &r1) && c.start_on == 1, "H28 start on");
	p = r1;
	p.start_on = -1;
	CHECK(remote_config(&c, &p) == -EINVAL, "H28 no start state");
	p = r1;
	p.key_min[1] = p.key_max[1] = p.key_min[2] = p.key_max[2] = -1;
	CHECK(!remote_config(&c, &p) && c.key_min[1] == -1 && c.key_max[1] == -1 && c.key_min[2] == -1 &&
	      c.key_max[2] == -1, "H28 no volume windows: the centre button only");
	p = r1;
	p.key_max[1] = 40;
	CHECK(remote_config(&c, &p) == -EINVAL, "H28 volume up max under its min");
	p = r1;
	p.key_min[2] = p.key_max[2] = -1;
	CHECK(remote_config(&c, &p) == -EINVAL, "H28 volume up without volume down");
	p = r1;
	p.key_max[2] = 350;
	CHECK(remote_config(&c, &p) == -EINVAL, "H28 empty volume down window");
	p = r1;
	p.key_max[0] = 0;
	CHECK(remote_config(&c, &p) == -EINVAL, "H28 empty centre window");
	p = r1;
	p.key_min[0] = -1;
	CHECK(remote_config(&c, &p) == -EINVAL, "H28 no centre window");
	p = r1;
	p.poll_ms = 0;
	CHECK(remote_config(&c, &p) == -EINVAL, "H28 poll 0");
	p = r1;
	p.hold_ms = 0;
	CHECK(remote_config(&c, &p) == -EINVAL, "H28 hold 0");
	p = r1;
	p.repeat_ms = -1;
	CHECK(remote_config(&c, &p) == -EINVAL, "H28 repeat -1");
	p = r1;
	p.reset_ms = 0;
	CHECK(remote_config(&c, &p) == -EINVAL, "H28 reset 0");
	for (hw = 0; hw <= 1; hw++) {
		struct core k = { .hw = hw, .fail_step = 8 };

		at = -1;
		rail_err = 0;
		e = core_probe(&k, &at, &rail_err);
		CHECK(e == -ENOENT && k.step == 8 && k.err == e, "H28 unknown switch, rail %d: probe %d step %d", hw, e,
		      k.step);
		CHECK(!k.adc && !k.open && !k.excl && !k.use && k.hw == hw && !k.loaded && at == -1 && !rail_err,
		      "H28 unknown switch, rail %d: adc %d open %d use %d hw %d loaded %d", hw, k.adc, k.open, k.use,
		      k.hw, k.loaded);
	}
}

static void h29(void)
{
	static const struct press up[] = { { 200, 100, 150 } };
	static const struct press down[] = { { 200, 300, 450 } };
	static const struct press hold[] = { { 200, 6000, 0 } };
	static const int kup[] = { RK_VOLUP, 1, RK_VOLUP, 0 };
	static const int kdown[] = { RK_VOLDOWN, 1, RK_VOLDOWN, 0 };
	static const int kff[] = { RK_FF, 1, RK_FF, 0 };
	struct sim s;

	run_presses(&s, hold, 1, 7000);
	CHECK(keys_are(&s, kff, 2) && s.ev[1].ms >= 5200 && s.ev[1].ms <= 5230 && s.r.state == RS_NONE,
	      "H29 our timing: a 6 s hold ends at the stuck play line, up at %d, state %d", s.nev > 1 ? s.ev[1].ms : -1,
	      s.r.state);
	sim_stock_keys = 1;
	run_presses(&s, up, 1, 2000);
	CHECK(keys_are(&s, kup, 2) && s.ev[0].ms >= 200 && s.ev[0].ms <= 220 && s.ev[1].ms >= 300 && s.ev[1].ms <= 320,
	      "H29 stock timing: volume up down at %d, up at %d", s.nev ? s.ev[0].ms : -1, s.nev > 1 ? s.ev[1].ms : -1);
	run_presses(&s, down, 1, 2000);
	CHECK(keys_are(&s, kdown, 2) && s.ev[0].ms >= 200 && s.ev[0].ms <= 220 && s.ev[1].ms >= 500 && s.ev[1].ms <= 520,
	      "H29 stock timing: volume down down at %d, up at %d", s.nev ? s.ev[0].ms : -1, s.nev > 1 ? s.ev[1].ms : -1);
	run_presses(&s, hold, 1, 7000);
	CHECK(keys_are(&s, kff, 2) && s.ev[1].ms >= 6200 && s.ev[1].ms <= 6220 && s.r.state == RS_REMOTE,
	      "H29 stock timing: a 6 s hold stays down, up at %d, state %d", s.nev > 1 ? s.ev[1].ms : -1, s.r.state);
	sim_stock_keys = 0;
}

static int src_h31(struct sim *s, int what, long long us)
{
	if (what == 0)
		return 1;
	if (what == 1)
		return IN1;
	return us / 1000 < s->p[0] ? 0 : IDLE;
}

static void v1_sim(struct sim *s, src_fn src)
{
	struct remote_param v1 = { { 0, 100, 400 }, { 10, 300, 600 }, 50, 500, 200, 500, 0, 3300, 0, 3300, 0, 0, 1, 0 };

	sim_init(s, 0, src);
	CHECK(!remote_config(&s->c, &v1), "V1 table refused");
	remote_init(&s->r, &s->c, 0);
}

static void h30(void)
{
	struct sim s;

	v1_sim(&s, src_remote);
	sim_run(&s, 3000);
	CHECK(s.r.state == RS_REMOTE && s.r.bias_on && !s.nev && s.r.probes == 1,
	      "H30 V1 table from on: state %d, %d keys, %u probes", s.r.state, s.nev, s.r.probes);
}

static void h31(void)
{
	struct sim s;

	v1_sim(&s, src_three_pole);
	sim_run(&s, 8000);
	CHECK(!s.nev && s.r.state == RS_NONE && !s.r.bias_on, "H31 no mic at on: %d keys, state %d", s.nev, s.r.state);
	v1_sim(&s, src_h31);
	s.p[0] = 560;
	sim_run(&s, 8000);
	CHECK(!s.nev && s.r.state == RS_REMOTE, "H31 play held through part of the probe: %d keys, state %d", s.nev,
	      s.r.state);
}

static int src_h32(struct sim *s, int what, long long us)
{
	int out = us >= s->p[0] * 1000LL && us < s->p[0] * 1000LL + s->p[1] * 1000LL;

	if (what == 0)
		return !out;
	if (what == 1)
		return out ? 0 : IN1;
	return us < s->p[0] * 1000LL ? 0 : IDLE;
}

static void h32(void)
{
	struct sim s;
	int k, i, n, at, worst = 0;

	for (k = 0; k < 200; k++) {
		sim_init(&s, 0, src_h32);
		s.p[0] = 5000 + k;
		s.p[1] = 100000;
		sim_run(&s, 3000);
		n = s.passes;
		sim_run(&s, 5000);
		CHECK(s.r.state == RS_NONE && s.passes - n <= 11, "H32 no remote: state %d, %d passes in 2 s", s.r.state,
		      s.passes - n);
		sim_run(&s, 7000);
		for (at = -1, i = 0; i < s.nvisit; i++)
			if (s.visits[i][0] == RS_UNPLUGGED && s.visits[i][1] >= s.p[0])
				at = s.visits[i][1] - s.p[0];
		CHECK(at >= 0 && at <= 500, "H32 pull at %d seen after %d ms", s.p[0], at);
		if (at > worst)
			worst = at;
		sim_init(&s, 0, src_h32);
		s.p[0] = 5000 + k;
		s.p[1] = 510;
		sim_run(&s, 8000);
		CHECK(s.r.state == RS_REMOTE, "H32 remote in %d ms after a pull at %d: state %d", s.p[1], s.p[0], s.r.state);
		sim_init(&s, 0, src_h32);
		s.p[0] = 5000 + k;
		s.p[1] = 240;
		sim_run(&s, 8000);
		CHECK(s.r.state == RS_NONE && s.r.probes == 1, "H32 plug out for 240 ms at %d: state %d probes %u", s.p[0],
		      s.r.state, s.r.probes);
	}
	printf("H32 a pull is seen after %d ms at the most\n", worst);
}

int main(int argc, char **argv)
{
	int p, o, st;

	dir = argc > 1 ? argv[1] : ".";
	h1();
	h2_h3();
	h4(0, &p, &o, &st);
	h5();
	h6();
	h7_h26();
	h8_h19("p2");
	h8_h19("p3");
	h9();
	h10();
	h11();
	h12();
	h13();
	h14("p1");
	h14("p4");
	h14_t1();
	h15();
	h16();
	h17();
	h18();
	h20();
	h21();
	h22();
	h23();
	h24();
	h25(0);
	h25(1);
	h27();
	h28();
	h29();
	h30();
	h31();
	h32();
	printf("remote_test: %d checks, %d failed\n", checks, failed);
	return failed ? 1 : 0;
}
