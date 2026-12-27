/* SPDX-License-Identifier: GPL-2.0 */
#ifndef AIC_POS_H
#define AIC_POS_H

enum { AIC_POS_IN, AIC_POS_END, AIC_POS_OUT };

struct aic_span {
	unsigned int at, len;
};

struct aic_tick {
	unsigned int pos, delta, part, n;
	int report;
	struct aic_span sp[2];
};

static inline int aic_pos_at(unsigned int addr, unsigned int start, unsigned int size, unsigned int *off)
{
	unsigned int d = addr - start;

	if (d < size) {
		*off = d;
		return AIC_POS_IN;
	}
	if (d == size) {
		*off = 0;
		return AIC_POS_END;
	}
	return AIC_POS_OUT;
}

static inline int aic_played(unsigned int old, unsigned int pos, unsigned int size, struct aic_span *sp)
{
	if (old == pos)
		return 0;
	sp[0].at = old;
	if (old < pos) {
		sp[0].len = pos - old;
		return 1;
	}
	sp[0].len = size - old;
	if (!pos)
		return 1;
	sp[1].at = 0;
	sp[1].len = pos;
	return 2;
}

static inline void aic_tick_step(int cls, unsigned int off, unsigned int old, unsigned int part, unsigned int size,
				 unsigned int period, struct aic_tick *t)
{
	t->pos = old;
	t->delta = 0;
	t->part = part;
	t->n = 0;
	t->report = 0;
	if (cls == AIC_POS_OUT || off == old)
		return;
	t->pos = off;
	t->delta = (off + size - old) % size;
	t->part = part + t->delta;
	t->report = t->part >= period;
	if (t->report)
		t->part %= period;
	t->n = aic_played(old, off, size, t->sp);
}

static inline void aic_pace_step(int cls, unsigned int off, unsigned int *pos, unsigned int *part, int *due,
				 unsigned int size, unsigned int period, struct aic_tick *t)
{
	aic_tick_step(cls, off, *pos, *part, size, period, t);
	*pos = t->pos;
	*part = t->part;
	if (t->report)
		*due = 1;
}

static inline int aic_pace_take(int *due)
{
	int was = *due;

	*due = 0;
	return was;
}

#endif
