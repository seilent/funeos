/* SPDX-License-Identifier: GPL-2.0 */
/* Changed for funeOS by seilent, 2026 */
#ifndef REMOTE_STATE_H
#define REMOTE_STATE_H

#define REMOTE_RD_SW	1
#define REMOTE_RD_CH1	2
#define REMOTE_RD_CH2	4

#define REMOTE_KEYS	8
#define REMOTE_RP_MAX	8

enum remote_st {
	RS_INIT,
	RS_UNPLUGGED,
	RS_SEATED,
	RS_PROBE,
	RS_REMOTE,
	RS_RECHECK,
	RS_NONE,
	RS_OFF,
};

enum remote_code {
	RK_VOLDOWN = 114,
	RK_VOLUP = 115,
	RK_NEXT = 163,
	RK_PLAY = 164,
	RK_PREV = 165,
	RK_REW = 168,
	RK_FF = 208,
};

enum remote_probe_kind {
	RP_FIRST,
	RP_RETRY,
	RP_RECHECK,
};

struct remote_cfg {
	int ch1_min, ch1_max;
	int settle_ms, probe_settle_ms, probe_ms, probe_reads, stock_settle;
	int remote_min, remote_max;
	int cut_reads, unplug_ms;
	int recheck_max, recheck_win_ms;
	int play_stuck_ms;
	int band_min, band_max, band_ms;
	int sw_ms, none_sw_ms, unplugged_sw_ms, unplugged_ch1_ms, recheck_ch1_ms, idle_ms;
	int backoff_fails, backoff_ms;
	int key_min[3], key_max[3];
	int poll_ms, hold_ms, repeat_ms, reset_ms;
	int stock_keys, start_on;
};

struct remote_param {
	int key_min[3], key_max[3];
	int poll_ms, hold_ms, repeat_ms, reset_ms;
	int sense_min, sense_max, remote_min, remote_max, band_min, band_max;
	int stock_keys, start_on;
};

struct remote_key {
	int code;
	int value;
};

struct remote_in {
	unsigned int now;
	unsigned int have;
	int sw, ch1, ch2;
	int req;
};

struct remote_out {
	int bias;
	int nkeys;
	struct remote_key keys[REMOTE_KEYS];
	unsigned int next;
	int plug_low;
	int sw_neg;
};

struct remote_dec {
	int prev, clicks, rels, held, rep, idle, code, down;
	int vol, vol_code, vol_wait, vol_down;
	int taint;
};

struct remote {
	struct remote_cfg c;
	int hold_n, repeat_n, reset_n;
	int state, bias_on, entered;
	unsigned int now, t_enter;
	unsigned int due_sw, due_ch1, due_ch2;
	int sw;
	int zero, one, good, band, band_said, play_on;
	unsigned int zero_at, one_at, good_at, band_at, play_at;
	int fails, backoff;
	int p_valid, p_low, p_high, p_bad, p_cut, p_out, p_retried, p_from_remote;
	int seat_probes, nrp;
	unsigned int rp[REMOTE_RP_MAX];
	int r_cut1, r_cut2;
	int sw_neg_said, dis_fails;
	struct remote_dec d;
	unsigned int probes, retries, rechecks, rail_err, plug_low;
	unsigned int reads, read_fails, backoffs;
};

struct remote_ops {
	void *ctx;
	int (*sw)(void *ctx);
	int (*adc_on)(void *ctx);
	void (*adc_off)(void *ctx);
	int (*get)(void *ctx);
	void (*put)(void *ctx);
	int (*is_on)(void *ctx);
	int (*off)(void *ctx);
	int (*input_add)(void *ctx);
	void (*input_del)(void *ctx);
	int (*group_add)(void *ctx);
	void (*group_del)(void *ctx);
	int (*thread)(void *ctx);
	void (*fail)(void *ctx, int step, int err);
	void (*load)(void *ctx, int on);
};

static inline int rs_after(unsigned int a, unsigned int b)
{
	return (int)(a - b) >= 0;
}

static inline int rs_since(unsigned int now, unsigned int t)
{
	return (int)(now - t) / 1000;
}

static inline void remote_defaults(struct remote_cfg *c)
{
	c->ch1_min = 2800;
	c->ch1_max = 3300;
	c->settle_ms = 300;
	c->probe_settle_ms = 200;
	c->probe_ms = 100;
	c->probe_reads = 5;
	c->stock_settle = 10;
	c->remote_min = 600;
	c->remote_max = 3000;
	c->cut_reads = 2;
	c->unplug_ms = 400;
	c->recheck_max = 3;
	c->recheck_win_ms = 60000;
	c->play_stuck_ms = 5000;
	c->band_min = 500;
	c->band_max = 2800;
	c->band_ms = 1000;
	c->sw_ms = 50;
	c->none_sw_ms = 200;
	c->unplugged_sw_ms = 200;
	c->unplugged_ch1_ms = 200;
	c->recheck_ch1_ms = 50;
	c->idle_ms = 200;
	c->backoff_fails = 3;
	c->backoff_ms = 200;
	c->key_min[0] = 0;
	c->key_max[0] = 10;
	c->key_min[1] = 50;
	c->key_max[1] = 250;
	c->key_min[2] = 350;
	c->key_max[2] = 550;
	c->poll_ms = 10;
	c->hold_ms = 500;
	c->repeat_ms = 200;
	c->reset_ms = 500;
	c->stock_keys = 0;
	c->start_on = 1;
}

static inline int remote_config(struct remote_cfg *c, const struct remote_param *p)
{
	int vol = p->key_min[1] >= 0 || p->key_max[1] >= 0 || p->key_min[2] >= 0 || p->key_max[2] >= 0;
	int i;

	remote_defaults(c);
	if (p->key_min[0] < 0 || p->key_max[0] <= p->key_min[0] || p->poll_ms <= 0 || p->hold_ms <= 0 ||
	    p->repeat_ms <= 0 || p->reset_ms <= 0)
		return -EINVAL;
	if (vol && (p->key_min[1] < 0 || p->key_max[1] < p->key_min[1] || p->key_min[2] <= 0 ||
		    p->key_max[2] <= p->key_min[2]))
		return -EINVAL;
	if (p->sense_min < 0 || p->sense_max <= p->sense_min || p->remote_min < 0 ||
	    p->remote_max <= p->remote_min || p->band_min < 0 || p->band_max < p->band_min ||
	    (p->stock_keys != 0 && p->stock_keys != 1) || (p->start_on != 0 && p->start_on != 1))
		return -EINVAL;
	for (i = 0; i < 3; i++) {
		c->key_min[i] = i && !vol ? -1 : p->key_min[i];
		c->key_max[i] = i && !vol ? -1 : p->key_max[i];
	}
	c->poll_ms = p->poll_ms;
	c->hold_ms = p->hold_ms;
	c->repeat_ms = p->repeat_ms;
	c->reset_ms = p->reset_ms;
	c->ch1_min = p->sense_min;
	c->ch1_max = p->sense_max;
	c->remote_min = p->remote_min;
	c->remote_max = p->remote_max;
	c->band_min = p->band_min;
	c->band_max = p->band_max;
	c->stock_keys = p->stock_keys;
	c->start_on = p->start_on;
	return 0;
}

static inline void rs_play_clear(struct remote_dec *d)
{
	d->prev = 0;
	d->clicks = 0;
	d->rels = 0;
	d->held = 0;
	d->rep = 0;
	d->idle = 0;
	d->code = 0;
	d->down = 0;
}

static inline void rs_dec_clear(struct remote_dec *d)
{
	rs_play_clear(d);
	d->vol = 0;
	d->vol_code = 0;
	d->vol_wait = 0;
	d->vol_down = 0;
}

static inline void rs_key(struct remote_out *o, int code, int value)
{
	if (o->nkeys < REMOTE_KEYS) {
		o->keys[o->nkeys].code = code;
		o->keys[o->nkeys].value = value;
		o->nkeys++;
	}
}

static inline void rs_release(struct remote *r, struct remote_out *o)
{
	if (r->d.down)
		rs_key(o, r->d.code, 0);
	if (r->d.vol_down)
		rs_key(o, r->d.vol, 0);
	rs_dec_clear(&r->d);
	r->d.taint = 0;
}

static inline void rs_enter(struct remote *r, int st)
{
	unsigned int now = r->now;

	r->state = st;
	r->t_enter = now;
	r->entered = 1;
	r->due_sw = now;
	r->due_ch1 = now;
	r->due_ch2 = now;
	r->zero = 0;
	r->good = 0;
	r->play_on = 0;
	r->r_cut1 = 0;
	r->r_cut2 = 0;
	if (st == RS_PROBE) {
		r->due_ch1 = now + r->c.probe_settle_ms * 1000;
		r->due_ch2 = r->due_ch1;
		r->p_valid = 0;
		r->p_low = 0;
		r->p_high = 0;
		r->p_bad = 0;
		r->p_cut = 0;
		r->p_out = 0;
		r->fails = 0;
		r->backoff = 0;
	}
	if (st == RS_SEATED) {
		r->one = 1;
		r->one_at = now;
	}
	if (st == RS_UNPLUGGED) {
		r->band = 0;
		r->band_said = 0;
		r->nrp = 0;
		r->seat_probes = 0;
		r->p_retried = 0;
		r->p_from_remote = 0;
	}
	if (st == RS_REMOTE) {
		rs_dec_clear(&r->d);
		r->d.taint = 0;
		r->p_retried = 0;
	}
}

static inline void rs_seat(struct remote *r)
{
	r->nrp = 0;
	r->seat_probes = 0;
	r->p_retried = 0;
	r->p_from_remote = 0;
	rs_enter(r, RS_SEATED);
}

static inline void rs_probe(struct remote *r, int kind)
{
	int i, n = 0, max = r->c.recheck_max;

	if (max > REMOTE_RP_MAX)
		max = REMOTE_RP_MAX;
	if (kind != RP_FIRST) {
		for (i = 0; i < r->nrp; i++)
			if (r->now - r->rp[i] < (unsigned int)r->c.recheck_win_ms * 1000)
				n++;
		if (n >= max) {
			rs_enter(r, RS_NONE);
			return;
		}
		if (r->nrp < max) {
			r->rp[r->nrp++] = r->now;
		} else {
			for (i = 1; i < max; i++)
				r->rp[i - 1] = r->rp[i];
			r->rp[max - 1] = r->now;
		}
		if (kind == RP_RETRY)
			r->retries++;
		else
			r->rechecks++;
	}
	r->probes++;
	r->seat_probes++;
	rs_enter(r, RS_PROBE);
}

static inline void remote_init(struct remote *r, const struct remote_cfg *c, unsigned int now)
{
	int poll = c->poll_ms > 0 ? c->poll_ms : 10;

	r->c = *c;
	r->c.poll_ms = poll;
	r->hold_n = (poll / 2 + c->hold_ms) / poll;
	r->repeat_n = (poll / 2 + c->repeat_ms) / poll;
	r->reset_n = (poll / 2 + c->reset_ms) / poll;
	r->now = now;
	r->bias_on = 0;
	rs_enter(r, RS_INIT);
	r->entered = 0;
}

static inline int rs_period(const struct remote *r, int x)
{
	int st = r->state, p = 0;

	if (x == REMOTE_RD_SW) {
		if (st == RS_UNPLUGGED)
			p = r->c.unplugged_sw_ms;
		else if (st == RS_NONE && !r->zero)
			p = r->c.none_sw_ms;
		else if (st == RS_INIT || st == RS_SEATED || st == RS_RECHECK || st == RS_NONE)
			p = r->c.sw_ms;
		return p;
	}
	if (x == REMOTE_RD_CH1) {
		if (st == RS_UNPLUGGED)
			p = r->c.unplugged_ch1_ms;
		else if (st == RS_RECHECK)
			p = r->c.recheck_ch1_ms;
		else if (st == RS_PROBE || st == RS_REMOTE)
			p = r->c.poll_ms;
		if (p && r->backoff && p < r->c.backoff_ms)
			p = r->c.backoff_ms;
		return p;
	}
	if ((st == RS_PROBE || st == RS_REMOTE) && !r->backoff)
		p = r->c.poll_ms;
	return p;
}

static inline unsigned int remote_due(const struct remote *r, unsigned int now)
{
	unsigned int due = 0;

	if (rs_period(r, REMOTE_RD_SW) && rs_after(now, r->due_sw))
		due |= REMOTE_RD_SW;
	if (rs_period(r, REMOTE_RD_CH1) && rs_after(now, r->due_ch1))
		due |= REMOTE_RD_CH1;
	if (rs_period(r, REMOTE_RD_CH2) && rs_after(now, r->due_ch2))
		due |= REMOTE_RD_CH2;
	return due;
}

static inline int rs_ch1_in(const struct remote *r, int v)
{
	return v >= r->c.ch1_min && v < r->c.ch1_max;
}

static inline int rs_probe_reads(const struct remote_cfg *c)
{
	return c->stock_keys ? c->stock_settle : c->probe_reads;
}

static inline unsigned int rs_probe_end(const struct remote *r)
{
	int ms = (rs_probe_reads(&r->c) + 1) * r->c.poll_ms;

	if (ms < r->c.probe_ms)
		ms = r->c.probe_ms;
	return r->t_enter + (r->c.probe_settle_ms + ms) * 1000;
}

static inline int rs_window(const struct remote *r, int v)
{
	int i;

	for (i = 0; i < 3; i++)
		if (v >= r->c.key_min[i] && v < r->c.key_max[i])
			return i;
	return -1;
}

static inline void rs_play(struct remote *r, int p, struct remote_out *o)
{
	struct remote_dec *d = &r->d;
	int code;

	if (p != d->prev) {
		if (p)
			d->clicks++;
		else
			d->rels++;
		d->idle = 0;
	} else if (p) {
		d->held++;
		if (d->held == r->hold_n)
			d->rep = r->repeat_n;
		else if (d->held > r->hold_n)
			d->rep++;
		if (d->rep >= r->repeat_n) {
			d->code = d->clicks == 1 ? RK_FF : d->clicks == 2 ? RK_REW : 0;
			if (d->code && !d->down && !d->taint) {
				rs_key(o, d->code, 1);
				d->down = 1;
			}
			d->rep = 0;
		}
	}
	if (!p && d->held >= r->hold_n) {
		if (d->down)
			rs_key(o, d->code, 0);
		rs_play_clear(d);
		return;
	}
	if (d->clicks > 0 && d->clicks == d->rels) {
		d->idle++;
		if (d->idle > r->reset_n) {
			code = d->clicks == 1 ? RK_PLAY : d->clicks == 2 ? RK_NEXT : d->clicks == 3 ? RK_PREV : 0;
			if (code && !d->taint) {
				rs_key(o, code, 1);
				rs_key(o, code, 0);
			}
			rs_play_clear(d);
			return;
		}
	}
	d->prev = p;
}

static inline void rs_decode(struct remote *r, int v, struct remote_out *o)
{
	struct remote_dec *d = &r->d;
	int w = rs_window(r, v);

	if (d->vol_wait && --d->vol_wait == 0) {
		if (!d->taint) {
			rs_key(o, d->vol_code, 1);
			rs_key(o, d->vol_code, 0);
		}
		d->vol_code = 0;
	}
	if (w == 0) {
		rs_play(r, 1, o);
	} else if (w > 0) {
		if (!d->vol) {
			d->vol = w == 1 ? RK_VOLUP : RK_VOLDOWN;
			if (r->c.stock_keys && !d->taint) {
				rs_key(o, d->vol, 1);
				d->vol_down = 1;
			}
		}
	} else {
		if (d->clicks)
			rs_play(r, 0, o);
		if (d->vol_down) {
			rs_key(o, d->vol, 0);
			d->vol_down = 0;
		} else if (d->vol && !d->vol_wait && !r->c.stock_keys) {
			d->vol_code = d->vol;
			d->vol_wait = r->c.cut_reads;
		}
		d->vol = 0;
	}
}

static inline int rs_dec_idle(const struct remote_dec *d)
{
	return !d->clicks && !d->held && !d->down && !d->vol && !d->vol_wait;
}

static inline void rs_zero_run(struct remote *r, int plugged, int ms)
{
	if (plugged) {
		r->zero = 0;
		return;
	}
	if (!r->zero) {
		r->zero = 1;
		r->zero_at = r->now;
	} else if (rs_since(r->now, r->zero_at) > ms) {
		rs_enter(r, RS_UNPLUGGED);
	}
}

static inline void rs_unplugged(struct remote *r, const struct remote_in *in, struct remote_out *o)
{
	int v;

	if ((in->have & REMOTE_RD_SW) && in->sw == 1) {
		rs_seat(r);
		return;
	}
	if (!(in->have & REMOTE_RD_CH1))
		return;
	v = in->ch1;
	if (v < 0)
		return;
	if (v >= r->c.band_min && v < r->c.band_max && r->sw != 1) {
		if (!r->band) {
			r->band = 1;
			r->band_at = r->now;
		} else if (!r->band_said && rs_since(r->now, r->band_at) >= r->c.band_ms) {
			r->band_said = 1;
			r->plug_low++;
			o->plug_low = 1;
		}
	} else {
		r->band = 0;
		r->band_said = 0;
	}
}

static inline void rs_seated(struct remote *r, const struct remote_in *in)
{
	if (!(in->have & REMOTE_RD_SW))
		return;
	if (in->sw == 1) {
		r->zero = 0;
		if (!r->one) {
			r->one = 1;
			r->one_at = r->now;
		} else if (rs_since(r->now, r->one_at) >= r->c.settle_ms) {
			rs_probe(r, r->seat_probes ? RP_RETRY : RP_FIRST);
		}
		return;
	}
	r->one = 0;
	rs_zero_run(r, 0, r->c.unplug_ms);
}

static inline void rs_probing(struct remote *r, const struct remote_in *in)
{
	unsigned int start = r->t_enter + r->c.probe_settle_ms * 1000;
	int v, reads = rs_probe_reads(&r->c);

	if ((in->have & REMOTE_RD_CH1) && rs_after(r->now, start)) {
		v = in->ch1;
		if (v >= 0 && rs_ch1_in(r, v)) {
			r->p_cut = 0;
		} else if (v >= 0) {
			r->p_bad = 1;
			if (++r->p_cut >= r->c.cut_reads) {
				rs_enter(r, RS_RECHECK);
				return;
			}
		}
	}
	if ((in->have & REMOTE_RD_CH2) && rs_after(r->now, start)) {
		v = in->ch2;
		if (v >= 0) {
			r->p_valid++;
			if (rs_window(r, v) != 0)
				r->p_out = 1;
			if (v < r->c.remote_min)
				r->p_low = 1;
			else if (v >= r->c.remote_max)
				r->p_high = 1;
		}
	}
	if (!rs_after(r->now, start + r->c.probe_ms * 1000))
		return;
	if (r->p_valid < reads && !rs_after(r->now, rs_probe_end(r)))
		return;
	if (r->p_valid < reads) {
		if (!r->p_retried) {
			r->p_retried = 1;
			rs_enter(r, RS_SEATED);
		} else {
			rs_enter(r, RS_NONE);
		}
	} else if (r->c.stock_keys && !r->p_out) {
		rs_enter(r, RS_NONE);
	} else if (!r->p_low && !r->p_high && !r->p_bad) {
		rs_enter(r, RS_REMOTE);
	} else if (r->p_from_remote && r->p_low && !r->p_high && !r->p_bad) {
		rs_enter(r, RS_RECHECK);
	} else {
		rs_enter(r, RS_NONE);
	}
}

static inline void rs_remote(struct remote *r, const struct remote_in *in, struct remote_out *o)
{
	int v, good = 0, idle = rs_dec_idle(&r->d);

	if (in->have & REMOTE_RD_CH1) {
		v = in->ch1;
		if (v >= 0 && rs_ch1_in(r, v)) {
			r->r_cut1 = 0;
			good = 1;
			if (idle)
				r->d.taint = 0;
		} else {
			r->d.taint = 1;
			if (v >= 0 && ++r->r_cut1 >= r->c.cut_reads) {
				rs_release(r, o);
				r->p_from_remote = 1;
				rs_enter(r, RS_RECHECK);
				return;
			}
		}
	}
	if (in->have & REMOTE_RD_CH2) {
		v = in->ch2;
		if (v >= 0) {
			if (v >= r->c.remote_max) {
				if (++r->r_cut2 >= r->c.cut_reads) {
					rs_release(r, o);
					rs_enter(r, RS_NONE);
					return;
				}
			} else {
				r->r_cut2 = 0;
			}
			if (v >= r->c.key_min[0] && v < r->c.key_max[0]) {
				if (!r->play_on) {
					r->play_on = 1;
					r->play_at = r->now;
				} else if (!r->c.stock_keys && rs_since(r->now, r->play_at) > r->c.play_stuck_ms) {
					rs_release(r, o);
					rs_enter(r, RS_NONE);
					return;
				}
			} else {
				r->play_on = 0;
			}
			rs_decode(r, v, o);
		}
	}
	if (good && rs_dec_idle(&r->d))
		r->d.taint = 0;
}

static inline void rs_recheck(struct remote *r, const struct remote_in *in)
{
	int v;

	if (in->have & REMOTE_RD_SW) {
		rs_zero_run(r, in->sw == 1, r->c.unplug_ms);
		if (r->state != RS_RECHECK)
			return;
	}
	if (!(in->have & REMOTE_RD_CH1))
		return;
	v = in->ch1;
	if (v >= 0 && rs_ch1_in(r, v)) {
		if (!r->good) {
			r->good = 1;
			r->good_at = r->now;
		} else if (rs_since(r->now, r->good_at) >= r->c.settle_ms) {
			rs_probe(r, RP_RECHECK);
		}
	} else {
		r->good = 0;
	}
}

static inline void rs_count(struct remote *r, const struct remote_in *in, unsigned int bit, int v)
{
	if (!(in->have & bit))
		return;
	r->reads++;
	if (v >= 0) {
		r->fails = 0;
		r->backoff = 0;
		return;
	}
	r->read_fails++;
	if (++r->fails >= r->c.backoff_fails && !r->backoff) {
		r->backoff = 1;
		r->backoffs++;
	}
}

static inline void rs_expire(struct remote *r)
{
	unsigned int win = (unsigned int)r->c.recheck_win_ms * 1000;
	int i;

	while (r->nrp && r->now - r->rp[0] >= win) {
		for (i = 1; i < r->nrp; i++)
			r->rp[i - 1] = r->rp[i];
		r->nrp--;
	}
}

static inline unsigned int rs_next(const struct remote *r)
{
	unsigned int next = r->now + r->c.idle_ms * 1000;
	unsigned int t;

	if (rs_period(r, REMOTE_RD_SW) && rs_after(next, r->due_sw))
		next = r->due_sw;
	if (rs_period(r, REMOTE_RD_CH1) && rs_after(next, r->due_ch1))
		next = r->due_ch1;
	if (rs_period(r, REMOTE_RD_CH2) && rs_after(next, r->due_ch2))
		next = r->due_ch2;
	if (r->state == RS_PROBE) {
		t = rs_probe_end(r);
		if (rs_after(next, t))
			next = t;
	}
	if (!rs_after(next, r->now))
		next = r->now;
	return next;
}

static inline void remote_step(struct remote *r, const struct remote_in *in, struct remote_out *o)
{
	int st;

	o->nkeys = 0;
	o->plug_low = 0;
	o->sw_neg = 0;
	r->now = in->now;
	r->entered = 0;
	rs_expire(r);
	rs_count(r, in, REMOTE_RD_CH1, in->ch1);
	rs_count(r, in, REMOTE_RD_CH2, in->ch2);
	if (in->have & REMOTE_RD_SW) {
		r->sw = in->sw;
		if (in->sw < 0 && !r->sw_neg_said) {
			r->sw_neg_said = 1;
			o->sw_neg = 1;
		}
	}
	st = r->state;
	if (!in->req && st != RS_OFF) {
		rs_release(r, o);
		rs_enter(r, RS_OFF);
	} else if (in->req && st == RS_OFF) {
		rs_enter(r, RS_UNPLUGGED);
	} else if (st == RS_INIT) {
		if (in->have & REMOTE_RD_SW) {
			if (in->sw == 1)
				rs_seat(r);
			else
				rs_enter(r, RS_UNPLUGGED);
		}
	} else if (st == RS_UNPLUGGED) {
		rs_unplugged(r, in, o);
	} else if (st == RS_SEATED) {
		rs_seated(r, in);
	} else if (st == RS_PROBE) {
		rs_probing(r, in);
	} else if (st == RS_REMOTE) {
		rs_remote(r, in, o);
	} else if (st == RS_RECHECK) {
		rs_recheck(r, in);
	} else if (st == RS_NONE) {
		if (in->have & REMOTE_RD_SW)
			rs_zero_run(r, in->sw == 1, r->c.unplug_ms - r->c.none_sw_ms + r->c.sw_ms);
	}
	if (!r->entered) {
		if (in->have & REMOTE_RD_SW)
			r->due_sw = r->now + rs_period(r, REMOTE_RD_SW) * 1000;
		if (in->have & REMOTE_RD_CH1)
			r->due_ch1 = r->now + rs_period(r, REMOTE_RD_CH1) * 1000;
		if (in->have & REMOTE_RD_CH2)
			r->due_ch2 = r->now + rs_period(r, REMOTE_RD_CH2) * 1000;
	}
	o->bias = r->state == RS_PROBE || r->state == RS_REMOTE;
	o->next = rs_next(r);
}

static inline int remote_rail(struct remote *r, int want, int ret, struct remote_out *o)
{
	if (want) {
		if (!ret) {
			r->bias_on = 1;
			return 0;
		}
		r->bias_on = 0;
		r->rail_err++;
		rs_release(r, o);
		rs_enter(r, RS_NONE);
		return 1;
	}
	if (!ret) {
		r->bias_on = 0;
		r->dis_fails = 0;
		return 0;
	}
	r->rail_err++;
	r->dis_fails++;
	return r->dis_fails == 1 || r->dis_fails % 10 == 0;
}

static inline int remote_probe(const struct remote_ops *op, int *rail_at_load, unsigned int *rail_err)
{
	void *x = op->ctx;
	int e, n;

	e = op->sw(x);
	if (e < 0) {
		op->fail(x, 8, e);
		return e;
	}
	e = op->adc_on(x);
	if (e) {
		op->fail(x, 1, e);
		return e;
	}
	e = op->get(x);
	if (e) {
		op->fail(x, 2, e);
		goto adc;
	}
	for (n = 0; n < 3; n++) {
		e = op->is_on(x);
		if (e >= 0)
			break;
	}
	if (e < 0) {
		op->fail(x, 3, e);
		goto put;
	}
	*rail_at_load = e > 0;
	op->load(x, e > 0);
	if (e > 0) {
		for (n = 0; n < 3; n++) {
			e = op->off(x);
			if (!e)
				break;
		}
		if (!e) {
			e = op->is_on(x);
			if (e > 0)
				e = -EIO;
		}
		if (e) {
			(*rail_err)++;
			op->fail(x, 4, e);
			goto put;
		}
	}
	e = op->input_add(x);
	if (e) {
		op->fail(x, 5, e);
		goto put;
	}
	e = op->group_add(x);
	if (e) {
		op->fail(x, 6, e);
		goto input;
	}
	e = op->thread(x);
	if (e) {
		op->fail(x, 7, e);
		goto group;
	}
	return 0;
group:
	op->group_del(x);
input:
	op->input_del(x);
put:
	op->put(x);
adc:
	op->adc_off(x);
	return e;
}

#endif
