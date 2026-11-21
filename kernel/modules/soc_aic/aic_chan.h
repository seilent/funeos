#ifndef AIC_CHAN_H
#define AIC_CHAN_H

struct aic_chan_cb {
	int (*request)(int tx);
	void (*release)(int tx);
};

static inline int aic_chan_new(int *pcms, const struct aic_chan_cb *cb)
{
	int ret;

	if (!*pcms) {
		ret = cb->request(1);
		if (ret)
			return ret;
		ret = cb->request(0);
		if (ret) {
			cb->release(1);
			return ret;
		}
	}
	++*pcms;
	return 0;
}

static inline void aic_chan_free(int *pcms, const struct aic_chan_cb *cb)
{
	if (--*pcms)
		return;
	cb->release(0);
	cb->release(1);
}

#endif
