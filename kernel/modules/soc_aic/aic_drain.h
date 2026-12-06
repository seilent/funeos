/* SPDX-License-Identifier: GPL-2.0 */
#ifndef AIC_DRAIN_H
#define AIC_DRAIN_H

#ifdef __KERNEL__
#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/types.h>
#else
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
#endif

#define AIC_DRAIN_US		20000
#define AIC_FORCED_US		(AIC_DRAIN_US + 20000)
#define AIC_SETTLE_US		20
#define AIC_SETTLE_MAX		1000
#define AIC_DR_TFL(v)		(((v) >> 8) & 0x3f)
#define AIC_DR_TFS		(1u << 3)
#define AIC_DR_SLAVE		3

#define AIC_TR_RECS		8
#define AIC_TR_ENTS		128
#define AIC_TR_PER_LINE		6
#define AIC_TR_LINE		256

struct aic_dr_guards {
	bool master;
	bool tdms_first;
	bool hold;
	bool settle;
	bool tfs_exit;
	bool flush_pass;
	bool fallback;
	bool erpl_stop;
};

static const struct aic_dr_guards aic_dr_order[4] = {
	[1] = { .master = true, .tdms_first = true, .hold = true, .settle = true, .tfs_exit = true,
		.flush_pass = true, .fallback = true },
	[2] = { .master = true, .tdms_first = true, .hold = true, .settle = true, .tfs_exit = true,
		.flush_pass = true, .fallback = true, .erpl_stop = true },
	[AIC_DR_SLAVE] = { .tdms_first = true },
};

static inline const struct aic_dr_guards *aic_dr_pick(const struct aic_dr_guards *tab, int master, int order)
{
	if (order < 1 || order > 2 || (tab[order].master && !master))
		return &tab[0];
	return &tab[order];
}

enum { AIC_PARAM_ORDER, AIC_PARAM_SETTLE, AIC_PARAM_FORCE };

static inline int aic_dr_param(int kind, int v, int enable_cnt)
{
	switch (kind) {
	case AIC_PARAM_ORDER:
		if (v < 0 || v > 2)
			return -EINVAL;
		return enable_cnt ? -EBUSY : 0;
	case AIC_PARAM_SETTLE:
		if (v < 1 || v > AIC_SETTLE_MAX)
			return -EINVAL;
		return enable_cnt ? -EBUSY : 0;
	default:
		return v == 0 || v == 1 ? 0 : -EINVAL;
	}
}

enum { AIC_TR_FREE, AIC_TR_OPEN, AIC_TR_CLOSED, AIC_TR_PRINTING };

enum { AIC_TR_START, AIC_TR_STOP, AIC_TR_END, AIC_TR_OPS, AIC_TR_INV_START, AIC_TR_INV_STOP };

static const char *const aic_tr_kinds[] = { "start", "stop", "end", "ops", "invstart", "invstop" };

enum {
	AIC_TP_TERM0 = 1,
	AIC_TP_TERM1,
	AIC_TP_OFF,
	AIC_TP_FLUSHED,
	AIC_TP_LAND,
	AIC_TP_SETTLE,
	AIC_TP_READ,
	AIC_TP_DONE,
	AIC_TP_STALE,
	AIC_TP_FORCED,
	AIC_TP_DISABLE,
	AIC_TP_ERPL,
	AIC_TP_REPORT,
	AIC_TP_BASE,
	AIC_TP_START,
};

struct aic_tr_ent {
	u32 t;
	u16 pt;
	u16 aux;
	u32 a;
	u32 b;
};

struct aic_tr_rec {
	u32 seq;
	u32 drops;
	u16 n;
	u16 over;
	u8 kind;
	u8 order;
	u8 state;
	struct aic_tr_ent e[AIC_TR_ENTS];
};

struct aic_tr_ring {
	struct aic_tr_rec rec[AIC_TR_RECS];
	u32 seq;
	u32 drops;
	bool shut;
};

static inline struct aic_tr_rec *aic_tr_claim(struct aic_tr_ring *ring, int kind, int order)
{
	struct aic_tr_rec *rec = NULL;
	u32 seq;
	int i;

	if (ring->shut)
		return NULL;
	seq = ++ring->seq;
	for (i = 0; i < AIC_TR_RECS && !rec; i++)
		if (ring->rec[i].state == AIC_TR_FREE)
			rec = &ring->rec[i];
	if (!rec) {
		ring->drops++;
		return NULL;
	}
	rec->seq = seq;
	rec->drops = ring->drops;
	rec->n = 0;
	rec->over = 0;
	rec->kind = kind;
	rec->order = order;
	rec->state = AIC_TR_OPEN;
	ring->drops = 0;
	return rec;
}

static inline void aic_tr_add(struct aic_tr_rec *rec, u32 t, u16 pt, u16 aux, u32 a, u32 b)
{
	struct aic_tr_ent *e;

	if (rec->n >= AIC_TR_ENTS) {
		if (rec->over < 0xffff)
			rec->over++;
		return;
	}
	e = &rec->e[rec->n++];
	e->t = t;
	e->pt = pt;
	e->aux = aux;
	e->a = a;
	e->b = b;
}

static inline void aic_tr_close(struct aic_tr_rec *rec)
{
	rec->state = AIC_TR_CLOSED;
}

static inline struct aic_tr_rec *aic_tr_next(struct aic_tr_ring *ring)
{
	struct aic_tr_rec *rec = NULL;
	int i;

	for (i = 0; i < AIC_TR_RECS; i++)
		if (ring->rec[i].state == AIC_TR_CLOSED && (!rec || (int)(ring->rec[i].seq - rec->seq) < 0))
			rec = &ring->rec[i];
	if (rec)
		rec->state = AIC_TR_PRINTING;
	return rec;
}

static inline void aic_tr_free(struct aic_tr_rec *rec)
{
	rec->state = AIC_TR_FREE;
}

static inline unsigned int aic_tr_lines(const struct aic_tr_rec *rec)
{
	return 1 + (rec->n + AIC_TR_PER_LINE - 1) / AIC_TR_PER_LINE;
}

static inline void aic_tr_line(const struct aic_tr_rec *rec, unsigned int i, char *buf, int len)
{
	unsigned int lines = aic_tr_lines(rec), k, end = i * AIC_TR_PER_LINE;
	int n;

	if (!i) {
		snprintf(buf, len, "tr %u 0/%u %s order %u n %u over %u drops %u", rec->seq, lines,
			 aic_tr_kinds[rec->kind], rec->order, rec->n, rec->over, rec->drops);
		return;
	}
	if (end > rec->n)
		end = rec->n;
	n = snprintf(buf, len, "tr %u %u/%u", rec->seq, i, lines);
	for (k = (i - 1) * AIC_TR_PER_LINE; k < end && n < len; k++)
		n += snprintf(buf + n, len - n, " %u:%u:%x:%x:%x", rec->e[k].t, rec->e[k].pt, rec->e[k].aux,
			      rec->e[k].a, rec->e[k].b);
}

enum {
	AIC_DR_RESUMED,
	AIC_DR_TIMEOUT,
	AIC_DR_FORCED,
	AIC_DR_NO_SUBMIT,
	AIC_DR_STOP_FULL,
	AIC_DR_INV_START_FULL,
	AIC_DR_INV_STOP_FULL,
};

struct aic_dr_cb {
	void (*terminate)(void);
	void (*tdms)(bool on);
	void (*erpl)(bool on);
	void (*enb)(bool on);
	void (*slave_stop)(void);
	void (*flush)(void);
	u32 (*aicsr)(void);
	u32 (*aicfr)(void);
	u32 (*dtc)(void);
	void (*delay)(u32 us);
	void (*sleep)(u32 min, u32 max);
	u64 (*clock)(void);
	void (*lock)(void);
	void (*unlock)(void);
	void (*timer_stop)(void);
	void (*timer_start)(void);
	int (*submit)(void);
	void (*resumed)(void);
	void (*stopped)(bool report);
	bool (*forced)(void);
	void (*note)(int what, u32 sr, u64 us);
};

struct aic_dr_run {
	const struct aic_dr_guards *g;
	u32 settle;
	struct aic_tr_rec *rec;
	u64 t0;
};

static inline void aic_dr_mark(const struct aic_dr_cb *cb, struct aic_dr_run *r, u16 pt, u16 aux, u32 a, u32 b)
{
	if (r->rec)
		aic_tr_add(r->rec, (u32)(cb->clock() - r->t0), pt, aux, a, b);
}

static inline void aic_dr_regs(const struct aic_dr_cb *cb, struct aic_dr_run *r, u16 pt, u32 sr)
{
	u32 dtc;

	if (!r->rec)
		return;
	dtc = cb->dtc();
	aic_dr_mark(cb, r, pt, cb->aicfr() & 0xffff, sr, dtc);
}

static inline void aic_dr_point(const struct aic_dr_cb *cb, struct aic_dr_run *r, u16 pt)
{
	if (r->rec)
		aic_dr_regs(cb, r, pt, cb->aicsr());
}

static inline void aic_dr_settle(const struct aic_dr_cb *cb, struct aic_dr_run *r, u32 sr)
{
	bool was = AIC_DR_TFL(sr), landed = false;
	u64 t1 = cb->clock(), d;

	do {
		cb->delay(2);
		sr = cb->aicsr();
		d = cb->clock() - t1;
		if (!landed && !was && AIC_DR_TFL(sr)) {
			landed = true;
			if (r->rec)
				aic_dr_mark(cb, r, AIC_TP_LAND, (u16)d, sr, cb->dtc());
		}
		was = AIC_DR_TFL(sr);
	} while (d < r->settle);
	aic_dr_regs(cb, r, AIC_TP_SETTLE, sr);
}

static inline bool aic_dr_empty(const struct aic_dr_guards *g, u32 sr)
{
	return !AIC_DR_TFL(sr) && (!g->tfs_exit || (sr & AIC_DR_TFS));
}

static inline bool aic_dr_drain(const struct aic_dr_cb *cb, struct aic_dr_run *r, bool flushed, u64 t0, u32 *sr,
				u64 *us)
{
	const struct aic_dr_guards *g = r->g;
	u64 start = cb->clock();
	u32 pass = 0;
	bool flush;

	for (;;) {
		flush = pass ? g->flush_pass : !flushed;
		if (flush)
			cb->flush();
		*sr = cb->aicsr();
		if (g->settle) {
			aic_dr_regs(cb, r, AIC_TP_FLUSHED, *sr);
			aic_dr_settle(cb, r, *sr);
			if (flush)
				cb->flush();
			*sr = cb->aicsr();
		}
		*us = cb->clock() - t0;
		aic_dr_regs(cb, r, AIC_TP_READ, *sr);
		pass++;
		if (aic_dr_empty(g, *sr) || cb->clock() - start >= AIC_DRAIN_US)
			break;
		cb->sleep(1000, 1200);
	}
	aic_dr_mark(cb, r, AIC_TP_DONE, pass, (u32)*us, *sr);
	return aic_dr_empty(g, *sr);
}

static inline bool aic_dr_resume(const struct aic_dr_cb *cb, struct aic_dr_run *r)
{
	const struct aic_dr_guards *g = r->g;
	u64 t0 = cb->clock(), us;
	bool forced = cb->forced(), ok;
	u32 sr;

	aic_dr_point(cb, r, AIC_TP_TERM0);
	cb->terminate();
	aic_dr_point(cb, r, AIC_TP_TERM1);
	cb->lock();
	if (g->tdms_first)
		cb->tdms(false);
	cb->erpl(false);
	aic_dr_point(cb, r, AIC_TP_OFF);
	if (!g->hold) {
		cb->flush();
		cb->unlock();
	}
	ok = aic_dr_drain(cb, r, !g->hold, t0, &sr, &us);
	if (g->hold)
		cb->unlock();
	if (forced) {
		while (cb->clock() - t0 < AIC_FORCED_US)
			cb->sleep(1000, 1200);
		cb->note(AIC_DR_FORCED, sr, us);
		aic_dr_mark(cb, r, AIC_TP_FORCED, ok, (u32)(cb->clock() - t0), sr);
		return false;
	}
	if (!ok) {
		cb->note(AIC_DR_TIMEOUT, sr, us);
		return false;
	}
	cb->note(AIC_DR_RESUMED, sr, us);
	if (!g->tdms_first)
		aic_dr_point(cb, r, AIC_TP_STALE);
	if (cb->submit()) {
		cb->note(AIC_DR_NO_SUBMIT, sr, us);
		return false;
	}
	cb->lock();
	if (g->tdms_first)
		aic_dr_point(cb, r, AIC_TP_STALE);
	cb->tdms(true);
	cb->erpl(true);
	cb->timer_start();
	cb->resumed();
	cb->unlock();
	return true;
}

static inline void aic_dr_stop(const struct aic_dr_cb *cb, struct aic_dr_run *r, bool fallback)
{
	const struct aic_dr_guards *g = r->g;
	bool skip = fallback && g->fallback;
	u64 us;
	u32 sr;

	if (!g->tdms_first)
		cb->slave_stop();
	cb->timer_stop();
	cb->delay(1000);
	aic_dr_point(cb, r, AIC_TP_TERM0);
	cb->terminate();
	aic_dr_point(cb, r, AIC_TP_TERM1);
	cb->lock();
	if (!g->tdms_first) {
		cb->enb(false);
		aic_dr_point(cb, r, AIC_TP_DISABLE);
	}
	cb->tdms(false);
	aic_dr_point(cb, r, AIC_TP_OFF);
	if (g->erpl_stop) {
		cb->erpl(false);
		aic_dr_point(cb, r, AIC_TP_ERPL);
	}
	if (skip)
		cb->flush();
	else if (!aic_dr_drain(cb, r, false, cb->clock(), &sr, &us))
		cb->note(AIC_DR_STOP_FULL, sr, us);
	if (g->tdms_first) {
		cb->slave_stop();
		cb->enb(false);
		aic_dr_point(cb, r, AIC_TP_DISABLE);
	}
	cb->erpl(false);
	aic_dr_point(cb, r, AIC_TP_ERPL);
	cb->stopped(!skip);
	cb->unlock();
}

static inline void aic_dr_inv_start(const struct aic_dr_cb *cb, struct aic_dr_run *r)
{
	u64 us;
	u32 sr;

	if (!aic_dr_drain(cb, r, false, cb->clock(), &sr, &us))
		cb->note(AIC_DR_INV_START_FULL, sr, us);
	cb->tdms(true);
	cb->erpl(true);
	cb->enb(true);
}

static inline void aic_dr_inv_stop(const struct aic_dr_cb *cb, struct aic_dr_run *r)
{
	u64 us;
	u32 sr;

	cb->lock();
	cb->enb(false);
	cb->tdms(false);
	if (!aic_dr_drain(cb, r, false, cb->clock(), &sr, &us))
		cb->note(AIC_DR_INV_STOP_FULL, sr, us);
	cb->erpl(false);
	cb->stopped(true);
	cb->unlock();
}

#endif
