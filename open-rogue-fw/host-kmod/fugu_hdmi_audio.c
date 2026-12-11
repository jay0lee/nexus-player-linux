// SPDX-License-Identifier: GPL-2.0-only OR MIT
/*
 * fugu_hdmi_audio.c - Clean-room ALSA PCM driver for Intel Moorefield (Tangier
 * Display Controller) HAD v1 HDMI Audio Engine (0x69000 in 00:02.0 VDC BAR0).
 *
 * Hardware Architecture:
 *   - Moorefield's Display Controller embeds a standalone 4-descriptor DMA
 *     audio packetizer ("HAD v1") at VDC BAR0 + 0x69000, independent of the
 *     Intel SST Audio DSP (00:0d.0) and requiring zero firmware blobs.
 *   - Hardware consumes 32-bit little-endian containers with 24-bit signed PCM
 *     samples in bits [23:0] (SNDRV_PCM_FORMAT_S24_LE) from 64-byte-aligned
 *     32-bit physical DRAM addresses (write-combined / uncached).
 *   - Buffer completion and underrun interrupts arrive via PIPEBSTAT bits
 *     [11:10] on our existing PCI-MSI vector (IRQ 110).
 */

#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/io.h>
#include <linux/math64.h>
#include <linux/pci.h>
#include <linux/slab.h>
#include <linux/spinlock.h>

#include "fugu_rgx_drv.h"

#if IS_REACHABLE(CONFIG_SND_PCM)

#include <sound/core.h>
#include <sound/initval.h>
#include <sound/pcm.h>
#include <sound/pcm_params.h>

/* Moorefield HAD v1 register offsets relative to VDC BAR0 + 0x69000 */
#define MRFLD_HAD_BASE              0x069000U
#define HAD_AUD_CONFIG              0x000U
#define HAD_AUD_CH_STATUS_0         0x008U
#define HAD_AUD_CH_STATUS_1         0x00CU
#define HAD_AUD_HDMI_CTS            0x010U
#define HAD_AUD_N_ENABLE            0x014U
#define HAD_AUD_SAMPLE_RATE         0x018U
#define HAD_AUD_BUF_CONFIG          0x020U
#define HAD_AUD_BUF_CH_SWAP         0x024U
#define HAD_AUD_BUF_ADDR(slot)      (0x040U + (u32)(slot) * 8U)
#define HAD_AUD_BUF_LEN(slot)       (0x044U + (u32)(slot) * 8U)
#define HAD_AUD_CNTL_ST             0x060U
#define HAD_AUD_HDMI_STATUS         0x068U
#define HAD_AUD_HDMIW_INFOFR        0x114U

/* HAD_AUD_CONFIG v1 bit definitions */
#define HAD_CFG_AUD_EN              BIT(0)
#define HAD_CFG_LAYOUT1             BIT(1)       /* 0: 2ch stereo, 1: 3..8ch */
#define HAD_CFG_NUM_CH_SHIFT        4U           /* 0:2ch, 1:4ch, 2:6ch, 3:8ch */
#define HAD_CFG_SILENCE_ON_UNDERRUN BIT(11)

/* HAD_AUD_BUF_ADDR flags */
#define HAD_BUF_VALID               BIT(0)
#define HAD_BUF_INTR_EN             BIT(1)

/* HAD_AUD_HDMI_CTS / HAD_AUD_N_ENABLE v1 programming enable */
#define HAD_CTS_N_PROG_EN           BIT(20)

/* HAD_AUD_CNTL_ST InfoFrame transmit control */
#define HAD_CNTL_DIP_FREQ_VSYNC     (1U << 16)
#define HAD_CNTL_DIP_ENABLE_AUDIO   (1U << 21)

/* HAD_AUD_HDMI_STATUS reset & sticky underrun bits */
#define HAD_STATUS_FUNCRST          BIT(0)
#define HAD_STATUS_SRDBG            BIT(1)
#define HAD_STATUS_UNDERRUN_MASK    0xC0000000U

/* IEC60958-3 channel status sampling frequency codes (bits [27:24]) */
#define IEC_FREQ_44_1KHZ            0x0U
#define IEC_FREQ_48KHZ              0x2U
#define IEC_FREQ_32KHZ              0x3U
#define IEC_FREQ_88_2KHZ            0x8U
#define IEC_FREQ_96KHZ              0xAU
#define IEC_FREQ_176_4KHZ           0xCU
#define IEC_FREQ_192KHZ             0xEU

/* 24-bit word length in HAD_AUD_CH_STATUS_1: max_24 (bit 0) | 24b (0x5 << 1) */
#define HAD_CH_STATUS1_S24          0x0000000BU

/* FIFO threshold & standard CEA channel swap (octal 76543210) */
#define HAD_FIFO_THRESHOLD          0x000000FEU
#define HAD_SWAP_LFE_CENTER         0x00FAC4C8U

/* CEA-861 Audio InfoFrame header word (Type=0x84, Version=0x01, Length=10) */
#define HAD_INFOFRAME_WORD1         0x000A0184U
#define HAD_DIP_TOTAL_WORDS         16U
#define HAD_HW_RING_SLOTS           4U

struct fugu_hdmi_audio {
	struct fugu_rgx_device *fdev;
	struct snd_card *card;
	struct snd_pcm *pcm;
	struct snd_pcm_substream *substream;

	spinlock_t lock;
	bool running;
	bool xrun;

	dma_addr_t dma_base;
	u32 buffer_bytes;
	u32 period_bytes;
	u32 num_periods;

	u32 curr_hw_slot;
	u32 next_period_idx;
	u64 bytes_rendered;
	u32 aud_cfg_base;

	u64 irq_periods;
	u64 underruns;
};

static inline u32 had_read(struct fugu_rgx_device *fdev, u32 off)
{
	return readl(fdev->vdc + MRFLD_HAD_BASE + off);
}

static inline void had_write(struct fugu_rgx_device *fdev, u32 off, u32 val)
{
	writel(val, fdev->vdc + MRFLD_HAD_BASE + off);
}

static void fugu_had_reset_hw(struct fugu_rgx_device *fdev)
{
	u32 st;
	int i;

	had_write(fdev, HAD_AUD_CONFIG, 0U);
	had_write(fdev, HAD_AUD_HDMI_STATUS, HAD_STATUS_FUNCRST);
	had_write(fdev, HAD_AUD_HDMI_STATUS, 0U);

	for (i = 0; i < 16; i++) {
		st = had_read(fdev, HAD_AUD_HDMI_STATUS);
		if (!(st & HAD_STATUS_UNDERRUN_MASK))
			break;
		st = (st & (HAD_STATUS_SRDBG | HAD_STATUS_FUNCRST)) |
		     ~HAD_STATUS_UNDERRUN_MASK;
		had_write(fdev, HAD_AUD_HDMI_STATUS, st);
	}
}

static int fugu_had_rate_params(unsigned int rate, u32 *out_n, u32 *out_iec)
{
	switch (rate) {
	case 32000:
		*out_n = 4096U;
		*out_iec = IEC_FREQ_32KHZ;
		return 0;
	case 44100:
		*out_n = 6272U;
		*out_iec = IEC_FREQ_44_1KHZ;
		return 0;
	case 48000:
		*out_n = 6144U;
		*out_iec = IEC_FREQ_48KHZ;
		return 0;
	case 88200:
		*out_n = 12544U;
		*out_iec = IEC_FREQ_88_2KHZ;
		return 0;
	case 96000:
		*out_n = 12288U;
		*out_iec = IEC_FREQ_96KHZ;
		return 0;
	case 176400:
		*out_n = 25088U;
		*out_iec = IEC_FREQ_176_4KHZ;
		return 0;
	case 192000:
		*out_n = 24576U;
		*out_iec = IEC_FREQ_192KHZ;
		return 0;
	default:
		return -EINVAL;
	}
}

static u8 fugu_had_cea_ca(unsigned int channels)
{
	switch (channels) {
	case 1:
	case 2:
		return 0x00U; /* FL, FR */
	case 3:
		return 0x01U; /* FL, FR, LFE */
	case 4:
		return 0x08U; /* FL, FR, RL, RR */
	case 5:
		return 0x0AU; /* FL, FR, LFE, FC, RL/RR */
	case 6:
		return 0x0BU; /* 5.1: FL, FR, LFE, FC, RL, RR */
	default:
		return 0x13U; /* 7.1: FL, FR, LFE, FC, RL, RR, RLC, RRC */
	}
}

static void fugu_had_prog_infoframe(struct fugu_rgx_device *fdev,
				    unsigned int channels)
{
	u32 word1 = HAD_INFOFRAME_WORD1;
	u32 word2 = ((channels - 1U) & 0x7U) << 8;
	u32 word3 = fugu_had_cea_ca(channels);
	u8 sum = 0;
	u32 i;

	for (i = 0; i < 4U; i++) {
		sum += (word1 >> (i * 8U)) & 0xFFU;
		sum += (word2 >> (i * 8U)) & 0xFFU;
		sum += (word3 >> (i * 8U)) & 0xFFU;
	}
	word2 |= (u8)(0U - sum);

	had_write(fdev, HAD_AUD_CNTL_ST, 0U);
	had_write(fdev, HAD_AUD_HDMIW_INFOFR, word1);
	had_write(fdev, HAD_AUD_HDMIW_INFOFR, word2);
	had_write(fdev, HAD_AUD_HDMIW_INFOFR, word3);
	for (i = 3U; i < HAD_DIP_TOTAL_WORDS; i++)
		had_write(fdev, HAD_AUD_HDMIW_INFOFR, 0U);

	had_write(fdev, HAD_AUD_CNTL_ST,
		  HAD_CNTL_DIP_FREQ_VSYNC | HAD_CNTL_DIP_ENABLE_AUDIO);
}

static const struct snd_pcm_hardware fugu_had_pcm_hw = {
	.info = SNDRV_PCM_INFO_INTERLEAVED |
		SNDRV_PCM_INFO_MMAP |
		SNDRV_PCM_INFO_MMAP_VALID |
		SNDRV_PCM_INFO_BATCH,
	.formats = SNDRV_PCM_FMTBIT_S24_LE,
	.rates = SNDRV_PCM_RATE_32000 |
		 SNDRV_PCM_RATE_44100 |
		 SNDRV_PCM_RATE_48000 |
		 SNDRV_PCM_RATE_88200 |
		 SNDRV_PCM_RATE_96000 |
		 SNDRV_PCM_RATE_176400 |
		 SNDRV_PCM_RATE_192000,
	.rate_min = 32000,
	.rate_max = 192000,
	.channels_min = 2,
	.channels_max = 8,
	.buffer_bytes_max = 512 * 1024,
	.period_bytes_min = 512,
	.period_bytes_max = 64 * 1024,
	.periods_min = 4,
	.periods_max = 256,
	.fifo_size = 0,
};

static int fugu_had_pcm_open(struct snd_pcm_substream *substream)
{
	struct fugu_hdmi_audio *ha = snd_pcm_substream_chip(substream);
	struct snd_pcm_runtime *runtime = substream->runtime;
	unsigned long flags;
	int ret;

	runtime->hw = fugu_had_pcm_hw;

	ret = snd_pcm_hw_constraint_step(runtime, 0,
					 SNDRV_PCM_HW_PARAM_PERIOD_BYTES, 64);
	if (ret < 0)
		return ret;

	ret = snd_pcm_hw_constraint_step(runtime, 0,
					 SNDRV_PCM_HW_PARAM_BUFFER_BYTES, 64);
	if (ret < 0)
		return ret;

	ret = snd_pcm_hw_constraint_integer(runtime, SNDRV_PCM_HW_PARAM_PERIODS);
	if (ret < 0)
		return ret;

	spin_lock_irqsave(&ha->lock, flags);
	ha->substream = substream;
	ha->running = false;
	ha->xrun = false;
	spin_unlock_irqrestore(&ha->lock, flags);
	return 0;
}

static int fugu_had_pcm_close(struct snd_pcm_substream *substream)
{
	struct fugu_hdmi_audio *ha = snd_pcm_substream_chip(substream);
	unsigned long flags;

	(void)substream;
	fugu_kms_set_audio_irq(ha->fdev, false);
	fugu_had_reset_hw(ha->fdev);

	spin_lock_irqsave(&ha->lock, flags);
	ha->running = false;
	ha->substream = NULL;
	spin_unlock_irqrestore(&ha->lock, flags);
	return 0;
}

static int fugu_had_pcm_prepare(struct snd_pcm_substream *substream)
{
	struct fugu_hdmi_audio *ha = snd_pcm_substream_chip(substream);
	struct fugu_rgx_device *fdev = ha->fdev;
	struct snd_pcm_runtime *runtime = substream->runtime;
	u32 n_val = 0, iec_freq = 0, tmds_khz, cts_val, num_ch_code, cfg;
	u32 period_bytes, buffer_bytes, num_periods, slot;
	unsigned long flags;
	int ret;

	ret = fugu_had_rate_params(runtime->rate, &n_val, &iec_freq);
	if (ret < 0)
		return ret;

	period_bytes = frames_to_bytes(runtime, runtime->period_size) & ~0x3FU;
	num_periods = runtime->periods;
	buffer_bytes = period_bytes * num_periods;
	if (!period_bytes || num_periods < HAD_HW_RING_SLOTS)
		return -EINVAL;

	if (upper_32_bits(runtime->dma_addr) != 0U)
		return -EINVAL;

	fugu_kms_set_audio_irq(fdev, false);
	fugu_had_reset_hw(fdev);

	tmds_khz = fdev->boot_mode.clock ? (u32)fdev->boot_mode.clock : 148500U;
	cts_val = (u32)div64_u64((u64)tmds_khz * (u64)n_val * 1000ULL,
				 128ULL * (u64)runtime->rate);

	had_write(fdev, HAD_AUD_N_ENABLE, HAD_CTS_N_PROG_EN | (n_val & 0xFFFFFU));
	had_write(fdev, HAD_AUD_HDMI_CTS, HAD_CTS_N_PROG_EN | (cts_val & 0xFFFFFU));

	fugu_had_prog_infoframe(fdev, runtime->channels);

	had_write(fdev, HAD_AUD_CH_STATUS_0, (iec_freq & 0xFU) << 24);
	had_write(fdev, HAD_AUD_CH_STATUS_1, HAD_CH_STATUS1_S24);
	had_write(fdev, HAD_AUD_BUF_CONFIG, HAD_FIFO_THRESHOLD);
	had_write(fdev, HAD_AUD_BUF_CH_SWAP, HAD_SWAP_LFE_CENTER);

	num_ch_code = (runtime->channels <= 2U) ? 0U :
		      ((runtime->channels <= 4U) ? 1U :
		      ((runtime->channels <= 6U) ? 2U : 3U));
	cfg = (num_ch_code << HAD_CFG_NUM_CH_SHIFT) | HAD_CFG_SILENCE_ON_UNDERRUN;
	if (runtime->channels > 2U)
		cfg |= HAD_CFG_LAYOUT1;
	had_write(fdev, HAD_AUD_CONFIG, cfg);

	spin_lock_irqsave(&ha->lock, flags);
	ha->dma_base = runtime->dma_addr;
	ha->period_bytes = period_bytes;
	ha->num_periods = num_periods;
	ha->buffer_bytes = buffer_bytes;
	ha->curr_hw_slot = 0U;
	ha->next_period_idx = HAD_HW_RING_SLOTS % num_periods;
	ha->bytes_rendered = 0ULL;
	ha->aud_cfg_base = cfg;
	ha->xrun = false;

	for (slot = 0U; slot < HAD_HW_RING_SLOTS; slot++) {
		u32 paddr = (u32)ha->dma_base + slot * period_bytes;

		had_write(fdev, HAD_AUD_BUF_LEN(slot), period_bytes);
		had_write(fdev, HAD_AUD_BUF_ADDR(slot),
			  paddr | HAD_BUF_VALID | HAD_BUF_INTR_EN);
	}
	spin_unlock_irqrestore(&ha->lock, flags);

	return 0;
}

static int fugu_had_pcm_trigger(struct snd_pcm_substream *substream, int cmd)
{
	struct fugu_hdmi_audio *ha = snd_pcm_substream_chip(substream);
	struct fugu_rgx_device *fdev = ha->fdev;
	unsigned long flags;
	u32 hdmib;

	switch (cmd) {
	case SNDRV_PCM_TRIGGER_START:
		/* Ensure WC CPU writes are visible in DRAM before HAD DMA starts */
		wmb();

		hdmib = readl(fdev->vdc + MRFLD_HDMIB);
		if ((hdmib & MRFLD_HDMIB_ENABLE) &&
		    !(hdmib & MRFLD_HDMIB_AUDIO_ENABLE)) {
			writel(hdmib | MRFLD_HDMIB_AUDIO_ENABLE,
			       fdev->vdc + MRFLD_HDMIB);
			(void)readl(fdev->vdc + MRFLD_HDMIB);
		}

		spin_lock_irqsave(&ha->lock, flags);
		ha->running = true;
		had_write(fdev, HAD_AUD_CONFIG, ha->aud_cfg_base | HAD_CFG_AUD_EN);
		(void)had_read(fdev, HAD_AUD_CONFIG);
		spin_unlock_irqrestore(&ha->lock, flags);

		fugu_kms_set_audio_irq(fdev, true);
		return 0;

	case SNDRV_PCM_TRIGGER_STOP:
	case SNDRV_PCM_TRIGGER_SUSPEND:
		fugu_kms_set_audio_irq(fdev, false);

		spin_lock_irqsave(&ha->lock, flags);
		ha->running = false;
		had_write(fdev, HAD_AUD_CONFIG, ha->aud_cfg_base);
		had_write(fdev, HAD_AUD_HDMI_STATUS, HAD_STATUS_FUNCRST);
		had_write(fdev, HAD_AUD_HDMI_STATUS, 0U);
		spin_unlock_irqrestore(&ha->lock, flags);
		return 0;

	default:
		return -EINVAL;
	}
}

static snd_pcm_uframes_t
fugu_had_pcm_pointer(struct snd_pcm_substream *substream)
{
	struct fugu_hdmi_audio *ha = snd_pcm_substream_chip(substream);
	struct snd_pcm_runtime *runtime = substream->runtime;
	unsigned long flags;
	u64 total_bytes;
	u32 rem, in_flight = 0, pos_bytes = 0;
	bool xrun;

	spin_lock_irqsave(&ha->lock, flags);
	xrun = ha->xrun;
	ha->xrun = false;
	if (!xrun && ha->running && ha->period_bytes) {
		rem = had_read(ha->fdev, HAD_AUD_BUF_LEN(ha->curr_hw_slot)) & 0xFFFFFU;
		if (rem <= ha->period_bytes)
			in_flight = ha->period_bytes - rem;
	}
	total_bytes = ha->bytes_rendered + in_flight;
	if (ha->buffer_bytes)
		div_u64_rem(total_bytes, ha->buffer_bytes, &pos_bytes);
	spin_unlock_irqrestore(&ha->lock, flags);

	if (xrun)
		return SNDRV_PCM_POS_XRUN;

	return bytes_to_frames(runtime, pos_bytes);
}

static const struct snd_pcm_ops fugu_had_pcm_ops = {
	.open = fugu_had_pcm_open,
	.close = fugu_had_pcm_close,
	.prepare = fugu_had_pcm_prepare,
	.trigger = fugu_had_pcm_trigger,
	.pointer = fugu_had_pcm_pointer,
};

void fugu_hdmi_audio_irq(struct fugu_rgx_device *fdev, u32 pipe_stat)
{
	struct fugu_hdmi_audio *ha = fdev->hdmi_audio;
	struct snd_pcm_substream *substream = NULL;
	unsigned long flags;
	u32 completed = 0U, checked;
	bool notify = false;

	if (!ha)
		return;

	/* Ensure any fresh userspace mmap WC writes are drained before refill */
	wmb();

	spin_lock_irqsave(&ha->lock, flags);
	if (!ha->running || !ha->substream || !ha->period_bytes) {
		spin_unlock_irqrestore(&ha->lock, flags);
		return;
	}
	substream = ha->substream;

	if (pipe_stat & MRFLD_PIPE_AUDIO_BUFDONE_STATUS) {
		for (checked = 0U; checked < HAD_HW_RING_SLOTS; checked++) {
			u32 slot = ha->curr_hw_slot;
			u32 rem = had_read(fdev, HAD_AUD_BUF_LEN(slot)) & 0xFFFFFU;
			u32 feed_addr;

			if (rem != 0U)
				break;

			ha->bytes_rendered += ha->period_bytes;
			feed_addr = (u32)ha->dma_base +
				    ha->next_period_idx * ha->period_bytes;

			had_write(fdev, HAD_AUD_BUF_LEN(slot), ha->period_bytes);
			had_write(fdev, HAD_AUD_BUF_ADDR(slot),
				  feed_addr | HAD_BUF_VALID | HAD_BUF_INTR_EN);

			ha->next_period_idx = (ha->next_period_idx + 1U) % ha->num_periods;
			ha->curr_hw_slot = (slot + 1U) & (HAD_HW_RING_SLOTS - 1U);
			completed++;
		}
		if (completed > 0U) {
			ha->irq_periods += completed;
			notify = true;
		}
	}

	if (pipe_stat & MRFLD_PIPE_AUDIO_UNDERRUN_STATUS) {
		fugu_had_reset_hw(fdev);
		ha->running = false;
		ha->xrun = true;
		ha->underruns++;
		notify = true;
	}
	spin_unlock_irqrestore(&ha->lock, flags);

	if (notify && substream)
		snd_pcm_period_elapsed(substream);
}

int fugu_hdmi_audio_init(struct fugu_rgx_device *fdev)
{
	struct fugu_hdmi_audio *ha;
	struct snd_card *card = NULL;
	struct snd_pcm *pcm = NULL;
	int ret;

	ret = dma_set_mask_and_coherent(&fdev->pdev->dev, DMA_BIT_MASK(32));
	if (ret)
		dev_warn(&fdev->pdev->dev, "32-bit DMA mask warning (%d)\n", ret);

	ret = snd_card_new(&fdev->pdev->dev, SNDRV_DEFAULT_IDX1, "FuguHDMI",
			   THIS_MODULE, sizeof(*ha), &card);
	if (ret < 0)
		return ret;

	ha = card->private_data;
	ha->fdev = fdev;
	ha->card = card;
	spin_lock_init(&ha->lock);

	strscpy(card->driver, "fugu_hdmi", sizeof(card->driver));
	strscpy(card->shortname, "Nexus Player HDMI", sizeof(card->shortname));
	snprintf(card->longname, sizeof(card->longname),
		 "Intel Moorefield HAD v1 HDMI Audio at %s irq %d",
		 pci_name(fdev->pdev), fdev->irq);

	ret = snd_pcm_new(card, "HDMI Audio", 0, 1, 0, &pcm);
	if (ret < 0)
		goto err_free_card;

	pcm->private_data = ha;
	pcm->info_flags = 0;
	strscpy(pcm->name, "Nexus Player HDMI PCM", sizeof(pcm->name));
	snd_pcm_set_ops(pcm, SNDRV_PCM_STREAM_PLAYBACK, &fugu_had_pcm_ops);

	/*
	 * Allocate write-combined 32-bit physical DMA pages so Moorefield's
	 * non-snooping VDC HAD engine reads coherent samples directly from DRAM.
	 */
	snd_pcm_set_managed_buffer_all(pcm, SNDRV_DMA_TYPE_DEV_WC,
				       &fdev->pdev->dev,
				       128 * 1024, 512 * 1024);

	ha->pcm = pcm;
	fugu_had_reset_hw(fdev);

	ret = snd_card_register(card);
	if (ret < 0)
		goto err_free_card;

	WRITE_ONCE(fdev->hdmi_audio, ha);
	dev_info(&fdev->pdev->dev,
		 "Moorefield HAD v1 HDMI Audio registered (ALSA card %d: %s)\n",
		 card->number, card->shortname);
	return 0;

err_free_card:
	snd_card_free(card);
	return ret;
}

void fugu_hdmi_audio_fini(struct fugu_rgx_device *fdev)
{
	struct fugu_hdmi_audio *ha = READ_ONCE(fdev->hdmi_audio);

	if (!ha)
		return;

	WRITE_ONCE(fdev->hdmi_audio, NULL);
	fugu_kms_set_audio_irq(fdev, false);
	fugu_had_reset_hw(fdev);
	snd_card_free(ha->card);
}

#else /* !IS_REACHABLE(CONFIG_SND_PCM) */

void fugu_hdmi_audio_irq(struct fugu_rgx_device *fdev, u32 pipe_stat)
{
	(void)fdev;
	(void)pipe_stat;
}

int fugu_hdmi_audio_init(struct fugu_rgx_device *fdev)
{
	(void)fdev;
	return 0;
}

void fugu_hdmi_audio_fini(struct fugu_rgx_device *fdev)
{
	(void)fdev;
}

#endif /* IS_REACHABLE(CONFIG_SND_PCM) */
