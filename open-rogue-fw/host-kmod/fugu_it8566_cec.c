// SPDX-License-Identifier: GPL-2.0-only OR MIT
/*
 * fugu_it8566_cec.c - Linux Media CEC Driver for the ITE IT8566 HDMI-CEC MCU
 * on the ASUS/Google Nexus Player (fugu).
 *
 * Hardware topology on Intel Moorefield (fugu):
 *   - I2C controller: DesignWare I2C1 at PCI 00:08.0 (8086:1195)
 *   - I2C address:    0x68 (standard IT8566 CEC firmware interface; SFI DEVS [28])
 *   - Interrupt:      Moorefield Tangier GPIO pin 55 (it8566_irq, falling-edge)
 *   - HDMI notifier:  PCI 00:02.0 (fugu_rgx_drm Atomic KMS HDMI-A-1 connector)
 *
 * IT8566 SMBus register protocol:
 *   - 0x90 (write 17B block): TX CEC frame [len (1..16), header, body...]
 *   - 0x91 (read  17B block): RX CEC frame [len (1..16), header, body...]
 *   - 0x92 (read/write 1B):   Logical Address (0x0..0xF)
 *   - 0x93 (read 1B):         Status byte:
 *       BIT(0) = BUS_ERR, BIT(1) = NACK, BIT(2) = TX_BUSY,
 *       BIT(3) = RX_BUSY, BIT(7) = TX_SUCCESS
 *   - 0xEC (read 8B block):   EC firmware version bytes (v[0].v[1].v[2])
 *
 * Supports both ACPI enumeration (if DSDT exposes an I2C1 child device) and
 * automatic instantiation on PCI 00:08.0 so existing U-Boot installs receive
 * working /dev/cec0 via standard apt kernel upgrades without reflashing U-Boot.
 */

#include <linux/acpi.h>
#include <linux/cec.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/gpio/consumer.h>
#include <linux/gpio/driver.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/pci.h>
#include <linux/seq_file.h>
#include <linux/workqueue.h>

#include <media/cec.h>
#include <media/cec-notifier.h>

#define IT8566_DRV_NAME			"it8566_hdmi_cec"
#define IT8566_I2C_ADDR			0x68U
#define IT8566_IRQ_GPIO_HWNUM		55U

/* Intel Moorefield PCI IDs */
#define PCI_DEVICE_ID_MRFLD_GFX		0x1480U
#define PCI_DEVICE_ID_MRFLD_I2C		0x1195U
#define PCI_DEVFN_MRFLD_I2C1		PCI_DEVFN(0x08, 0)
#define PCI_DEVFN_MRFLD_GPIO		PCI_DEVFN(0x0c, 0)

/* IT8566 SMBus commands */
#define IT8566_CMD_CEC_WRITE		0x90U
#define IT8566_CMD_CEC_READ		0x91U
#define IT8566_CMD_CEC_LA		0x92U
#define IT8566_CMD_CEC_STATUS		0x93U
#define IT8566_CMD_EC_VERSION		0xECU

#define IT8566_CEC_BLOCK_LEN		17U
#define IT8566_TX_POLL_RETRIES		30U
#define IT8566_RX_I2C_RETRIES		5U

/* IT8566 status byte bits (cmd 0x93) */
#define IT8566_STAT_BUS_ERR		BIT(0)
#define IT8566_STAT_NACK		BIT(1)
#define IT8566_STAT_TX_BUSY		BIT(2)
#define IT8566_STAT_RX_BUSY		BIT(3)
#define IT8566_STAT_TX_SUCCESS		BIT(7)

static unsigned int i2c_addr = IT8566_I2C_ADDR;
module_param(i2c_addr, uint, 0444);
MODULE_PARM_DESC(i2c_addr, "7-bit I2C address of IT8566 CEC MCU on I2C1 (default 0x68)");

static unsigned int default_phys_addr = 0x1000;
module_param(default_phys_addr, uint, 0644);
MODULE_PARM_DESC(default_phys_addr, "Fallback HDMI CEC physical address if EDID unavailable (default 0x1000 = 1.0.0.0)");

static bool auto_probe = true;
module_param(auto_probe, bool, 0444);
MODULE_PARM_DESC(auto_probe, "Auto-instantiate IT8566 on Moorefield I2C1 (00:08.0) when absent from ACPI");

struct it8566_cec {
	struct i2c_client *client;
	struct cec_adapter *adap;
	struct cec_notifier *notifier;
	struct mutex i2c_lock;

	/* Async TX work so adap_transmit stays non-blocking per Linux CEC API */
	struct work_struct tx_work;
	struct cec_msg tx_msg;
	bool enabled;

	/* Optional GPIO fallback when client->irq is not pre-populated by ACPI */
	struct gpio_device *gdev;
	struct gpio_desc *irq_gpiod;
	int irq;

	/* Cached telemetry */
	u8 fw_ver[3];
	bool fw_ver_valid;
	u8 current_la;
	u64 tx_count;
	u64 rx_count;
	u64 tx_nack_count;
	u64 tx_err_count;
};

static struct i2c_client *it8566_auto_client;

static int it8566_read_status(struct it8566_cec *cec, u8 *status)
{
	int ret = i2c_smbus_read_byte_data(cec->client, IT8566_CMD_CEC_STATUS);

	if (ret < 0)
		return ret;
	*status = (u8)ret;
	return 0;
}

static int it8566_cec_adap_enable(struct cec_adapter *adap, bool enable)
{
	struct it8566_cec *cec = cec_get_drvdata(adap);

	mutex_lock(&cec->i2c_lock);
	cec->enabled = enable;
	if (!enable) {
		/* Set LA to unregistered (0xF) when disabled */
		i2c_smbus_write_byte_data(cec->client, IT8566_CMD_CEC_LA,
					  CEC_LOG_ADDR_INVALID);
		cec->current_la = CEC_LOG_ADDR_INVALID;
	}
	mutex_unlock(&cec->i2c_lock);

	return 0;
}

static int it8566_cec_adap_log_addr(struct cec_adapter *adap, u8 logical_addr)
{
	struct it8566_cec *cec = cec_get_drvdata(adap);
	u8 hw_la = (logical_addr == CEC_LOG_ADDR_INVALID) ? 0x0FU : (logical_addr & 0x0FU);
	int ret;

	mutex_lock(&cec->i2c_lock);
	ret = i2c_smbus_write_byte_data(cec->client, IT8566_CMD_CEC_LA, hw_la);
	if (!ret)
		cec->current_la = hw_la;
	mutex_unlock(&cec->i2c_lock);

	if (ret) {
		dev_err(&cec->client->dev, "Failed to set logical address 0x%x: %d\n",
			hw_la, ret);
		return ret;
	}

	dev_dbg(&cec->client->dev, "Set logical address 0x%x\n", hw_la);
	return 0;
}

static void it8566_cec_tx_worker(struct work_struct *work)
{
	struct it8566_cec *cec = container_of(work, struct it8566_cec, tx_work);
	struct cec_msg msg;
	u8 tx_buf[IT8566_CEC_BLOCK_LEN] = { 0 };
	u8 status = 0;
	bool is_broadcast, nak;
	u8 tx_result = CEC_TX_STATUS_ERROR;
	int ret;
	unsigned int poll_cnt;

	mutex_lock(&cec->i2c_lock);
	msg = cec->tx_msg;

	if (msg.len == 0 || msg.len > CEC_MAX_MSG_SIZE) {
		cec->tx_err_count++;
		mutex_unlock(&cec->i2c_lock);
		cec_transmit_attempt_done(cec->adap, CEC_TX_STATUS_ERROR);
		return;
	}

	/* Wait briefly if MCU is mid-RX/TX before starting a new frame */
	for (poll_cnt = 0; poll_cnt < 10U; poll_cnt++) {
		ret = it8566_read_status(cec, &status);
		if (ret < 0) {
			cec->tx_err_count++;
			mutex_unlock(&cec->i2c_lock);
			dev_err(&cec->client->dev, "TX pre-status I2C error: %d\n", ret);
			cec_transmit_attempt_done(cec->adap, CEC_TX_STATUS_ERROR);
			return;
		}
		if (!(status & (IT8566_STAT_RX_BUSY | IT8566_STAT_TX_BUSY)))
			break;
		mutex_unlock(&cec->i2c_lock);
		usleep_range(5000, 6000);
		mutex_lock(&cec->i2c_lock);
	}

	if (status & (IT8566_STAT_RX_BUSY | IT8566_STAT_TX_BUSY)) {
		mutex_unlock(&cec->i2c_lock);
		cec_transmit_attempt_done(cec->adap, CEC_TX_STATUS_ARB_LOST);
		return;
	}
	if (status & IT8566_STAT_BUS_ERR) {
		/*
		 * Note: A sticky BUS_ERR from a previous transfer clears once
		 * a new TX begins; do not blindly abort before attempting TX.
		 */
		dev_dbg(&cec->client->dev, "Pre-TX status=0x%02x (continuing)\n", status);
	}

	/*
	 * 2. Pack 17-byte IT8566 TX block:
	 *    tx_buf[0]     = total CEC frame length (1..16 bytes, including header)
	 *    tx_buf[1..16] = header + opcode + operands
	 */
	tx_buf[0] = (u8)msg.len;
	memcpy(&tx_buf[1], msg.msg, msg.len);

	ret = i2c_smbus_write_i2c_block_data(cec->client, IT8566_CMD_CEC_WRITE,
					     IT8566_CEC_BLOCK_LEN, tx_buf);
	if (ret < 0) {
		cec->tx_err_count++;
		mutex_unlock(&cec->i2c_lock);
		dev_err(&cec->client->dev, "TX write block I2C error: %d\n", ret);
		cec_transmit_attempt_done(cec->adap, CEC_TX_STATUS_ERROR);
		return;
	}

	/*
	 * 3. Poll status until IT8566 finishes transmitting on the CEC wire.
	 *    One CEC frame takes ~28.5 ms (1-byte poll) up to ~400 ms (16 bytes).
	 *    Check at 10 ms intervals after an initial 25 ms wait so we don't
	 *    miss fast completion or overlap with the peer's immediate reply.
	 */
	mutex_unlock(&cec->i2c_lock);
	usleep_range(25000, 26000);
	mutex_lock(&cec->i2c_lock);

	for (poll_cnt = 0; poll_cnt < IT8566_TX_POLL_RETRIES; poll_cnt++) {
		ret = it8566_read_status(cec, &status);
		if (ret < 0) {
			status = IT8566_STAT_BUS_ERR;
			break;
		}
		if (!(status & IT8566_STAT_TX_BUSY))
			break;
		mutex_unlock(&cec->i2c_lock);
		usleep_range(10000, 11000);
		mutex_lock(&cec->i2c_lock);
	}

	/* 4. Translate IT8566 status bits to Linux Media CEC TX result */
	is_broadcast = cec_msg_is_broadcast(&msg);
	nak = !!(status & IT8566_STAT_NACK);

	if (status & IT8566_STAT_TX_BUSY) {
		cec->tx_err_count++;
		tx_result = CEC_TX_STATUS_ARB_LOST;
	} else if (status & IT8566_STAT_BUS_ERR) {
		/*
		 * IT8566 sets BUS_ERR when the CEC wire is busy (e.g. peer TV
		 * sent a concurrent POLL/reply right after our POLL). Report
		 * ARB_LOST so the Linux CEC core retries after signal-free time
		 * instead of hard-failing the frame.
		 */
		cec->tx_err_count++;
		tx_result = CEC_TX_STATUS_ARB_LOST;
	} else if ((!is_broadcast && nak) || (is_broadcast && !nak)) {
		/*
		 * Per CEC 1.4 spec & ASUS IT8566 firmware:
		 *   - Direct message:    ACK bit 1 (NACK set) means destination did not ACK
		 *   - Broadcast message: ACK bit is inverted; NACK clear means rejected
		 */
		cec->tx_nack_count++;
		tx_result = CEC_TX_STATUS_NACK;
	} else {
		cec->tx_count++;
		tx_result = CEC_TX_STATUS_OK;
	}

	mutex_unlock(&cec->i2c_lock);
	/* Give IT8566 MCU >= 12 ms inter-frame recovery before next TX */
	usleep_range(12000, 14000);
	cec_transmit_attempt_done(cec->adap, tx_result);
}

static int it8566_cec_adap_transmit(struct cec_adapter *adap, u8 attempts,
				    u32 signal_free_time, struct cec_msg *msg)
{
	struct it8566_cec *cec = cec_get_drvdata(adap);

	(void)attempts;
	(void)signal_free_time;

	mutex_lock(&cec->i2c_lock);
	cec->tx_msg = *msg;
	mutex_unlock(&cec->i2c_lock);

	schedule_work(&cec->tx_work);
	return 0;
}

static void it8566_cec_adap_status(struct cec_adapter *adap,
				   struct seq_file *file)
{
	struct it8566_cec *cec = cec_get_drvdata(adap);
	u8 status = 0;
	int ret;

	mutex_lock(&cec->i2c_lock);
	ret = it8566_read_status(cec, &status);
	mutex_unlock(&cec->i2c_lock);

	seq_printf(file, "I2C address: 0x%02x (IRQ %d)\n", cec->client->addr, cec->irq);
	if (cec->fw_ver_valid)
		seq_printf(file, "IT8566 FW version: %x.%x.%x\n",
			   cec->fw_ver[0], cec->fw_ver[1], cec->fw_ver[2]);
	seq_printf(file, "Logical address: 0x%x\n", cec->current_la);
	if (!ret)
		seq_printf(file, "MCU status: 0x%02x\n", status);
	seq_printf(file, "TX ok=%llu nack=%llu err=%llu | RX=%llu\n",
		   cec->tx_count, cec->tx_nack_count, cec->tx_err_count, cec->rx_count);
}

static const struct cec_adap_ops it8566_cec_adap_ops = {
	.adap_enable = it8566_cec_adap_enable,
	.adap_log_addr = it8566_cec_adap_log_addr,
	.adap_transmit = it8566_cec_adap_transmit,
	.adap_status = it8566_cec_adap_status,
};

static irqreturn_t it8566_cec_irq_thread(int irq, void *dev_id)
{
	struct it8566_cec *cec = dev_id;
	struct cec_msg msg = { };
	u8 rx_buf[IT8566_CEC_BLOCK_LEN] = { 0 };
	int ret = -EIO;
	unsigned int retry;

	mutex_lock(&cec->i2c_lock);
	for (retry = 0; retry < IT8566_RX_I2C_RETRIES; retry++) {
		ret = i2c_smbus_read_i2c_block_data(cec->client, IT8566_CMD_CEC_READ,
						    IT8566_CEC_BLOCK_LEN, rx_buf);
		if (ret >= 0)
			break;
		usleep_range(2000, 3000);
	}

	if (ret < 0) {
		mutex_unlock(&cec->i2c_lock);
		dev_err(&cec->client->dev, "RX block read failed: %d\n", ret);
		return IRQ_HANDLED;
	}

	if (rx_buf[0] < 1 || rx_buf[0] > CEC_MAX_MSG_SIZE) {
		mutex_unlock(&cec->i2c_lock);
		dev_dbg(&cec->client->dev, "Ignoring RX packet with invalid len=%u\n",
			rx_buf[0]);
		return IRQ_HANDLED;
	}

	msg.len = rx_buf[0];
	memcpy(msg.msg, &rx_buf[1], msg.len);
	cec->rx_count++;
	mutex_unlock(&cec->i2c_lock);

	cec_received_msg(cec->adap, &msg);
	return IRQ_HANDLED;
}

static int it8566_match_mrfld_gpio(struct gpio_chip *gc, const void *data)
{
	struct pci_dev *pdev;

	(void)data;
	if (!gc->parent || !dev_is_pci(gc->parent))
		return 0;

	pdev = to_pci_dev(gc->parent);
	return pdev->vendor == PCI_VENDOR_ID_INTEL &&
	       pdev->devfn == PCI_DEVFN_MRFLD_GPIO;
}

static int it8566_acquire_irq(struct it8566_cec *cec)
{
	struct device *dev = &cec->client->dev;
	struct gpio_desc *gpiod;
	int irq;

	/* Prefer IRQ already wired via ACPI GpioInt() */
	if (cec->client->irq > 0) {
		cec->irq = cec->client->irq;
		return 0;
	}

	/* Try ACPI/fwnode named GPIO if present */
	gpiod = devm_gpiod_get_optional(dev, "irq", GPIOD_IN);
	if (!IS_ERR_OR_NULL(gpiod)) {
		irq = gpiod_to_irq(gpiod);
		if (irq > 0) {
			cec->irq_gpiod = gpiod;
			cec->irq = irq;
			return 0;
		}
	}

	/*
	 * Fallback for existing U-Boot DSDTs without an IT8566 ACPI child node:
	 * bind directly to Moorefield Tangier GPIO pin 55 (SFI "it8566_irq").
	 */
	cec->gdev = gpio_device_find(NULL, it8566_match_mrfld_gpio);
	if (!cec->gdev) {
		dev_info(dev, "Moorefield GPIO controller not ready yet; deferring\n");
		return -EPROBE_DEFER;
	}

	gpiod = gpio_device_get_desc(cec->gdev, IT8566_IRQ_GPIO_HWNUM);
	if (IS_ERR(gpiod)) {
		int err = PTR_ERR(gpiod);

		gpio_device_put(cec->gdev);
		cec->gdev = NULL;
		return err;
	}

	gpiod_direction_input(gpiod);
	irq = gpiod_to_irq(gpiod);
	if (irq <= 0) {
		gpio_device_put(cec->gdev);
		cec->gdev = NULL;
		return irq < 0 ? irq : -EINVAL;
	}

	cec->irq_gpiod = gpiod;
	cec->irq = irq;
	return 0;
}

static int it8566_cec_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct it8566_cec *cec;
	struct pci_dev *gfx_pdev;
	u8 ver_buf[8] = { 0 };
	u8 status = 0;
	u32 caps;
	int ret;

	if (!i2c_check_functionality(client->adapter,
				     I2C_FUNC_SMBUS_BYTE_DATA |
				     I2C_FUNC_SMBUS_I2C_BLOCK)) {
		dev_err(dev, "I2C adapter lacks SMBus byte + I2C block support\n");
		return -EIO;
	}

	cec = devm_kzalloc(dev, sizeof(*cec), GFP_KERNEL);
	if (!cec)
		return -ENOMEM;

	cec->client = client;
	cec->current_la = CEC_LOG_ADDR_INVALID;
	mutex_init(&cec->i2c_lock);
	INIT_WORK(&cec->tx_work, it8566_cec_tx_worker);
	i2c_set_clientdata(client, cec);

	/* Probe MCU presence over I2C before registering /dev/cec0 */
	ret = it8566_read_status(cec, &status);
	if (ret < 0) {
		dev_err(dev, "IT8566 not responding at I2C 0x%02x: %d\n",
			client->addr, ret);
		return ret;
	}

	/* Read optional EC firmware version (cmd 0xEC, 8-byte block) */
	if (i2c_smbus_read_i2c_block_data(client, IT8566_CMD_EC_VERSION,
					  sizeof(ver_buf), ver_buf) >= 3) {
		cec->fw_ver[0] = ver_buf[0];
		cec->fw_ver[1] = ver_buf[1];
		cec->fw_ver[2] = ver_buf[2];
		cec->fw_ver_valid = true;
	}

	ret = it8566_acquire_irq(cec);
	if (ret)
		return ret;

	caps = CEC_CAP_DEFAULTS | CEC_CAP_PHYS_ADDR;
	cec->adap = cec_allocate_adapter(&it8566_cec_adap_ops, cec,
					 "fugu-it8566-cec", caps, 1);
	if (IS_ERR(cec->adap)) {
		ret = PTR_ERR(cec->adap);
		goto err_gpio;
	}

	/* Bind to Moorefield KMS HDMI connector notifier if present */
	gfx_pdev = pci_get_device(PCI_VENDOR_ID_INTEL, PCI_DEVICE_ID_MRFLD_GFX, NULL);
	if (gfx_pdev) {
		cec->notifier = cec_notifier_cec_adap_register(&gfx_pdev->dev,
							       NULL, cec->adap);
		pci_dev_put(gfx_pdev);
		if (!cec->notifier) {
			ret = -ENOMEM;
			goto err_delete_adap;
		}
	}

	ret = devm_request_threaded_irq(dev, cec->irq, NULL,
					it8566_cec_irq_thread,
					IRQF_TRIGGER_FALLING | IRQF_ONESHOT,
					IT8566_DRV_NAME, cec);
	if (ret) {
		dev_err(dev, "Failed to request CEC IRQ %d: %d\n", cec->irq, ret);
		goto err_notifier;
	}

	ret = cec_register_adapter(cec->adap, dev);
	if (ret) {
		dev_err(dev, "Failed to register CEC adapter: %d\n", ret);
		goto err_notifier;
	}

	/*
	 * If KMS has not supplied an EDID physical address yet (e.g. boot mode
	 * without DDC EDID readback), apply the configurable fallback PA so
	 * userspace (cec-ctl / Kodi / TV remote) works immediately.
	 */
	if (cec->adap->phys_addr == CEC_PHYS_ADDR_INVALID &&
	    default_phys_addr != CEC_PHYS_ADDR_INVALID &&
	    default_phys_addr <= 0xFFFFU) {
		cec_s_phys_addr(cec->adap, (u16)default_phys_addr, false);
	}

	dev_info(dev,
		 "ITE IT8566 HDMI-CEC ready at I2C 0x%02x IRQ %d (FW=%s%x.%x.%x status=0x%02x PA=%x.%x.%x.%x)\n",
		 client->addr, cec->irq,
		 cec->fw_ver_valid ? "" : "unknown/",
		 cec->fw_ver[0], cec->fw_ver[1], cec->fw_ver[2],
		 status,
		 (cec->adap->phys_addr >> 12) & 0xF,
		 (cec->adap->phys_addr >> 8) & 0xF,
		 (cec->adap->phys_addr >> 4) & 0xF,
		 cec->adap->phys_addr & 0xF);
	return 0;

err_notifier:
	if (cec->notifier)
		cec_notifier_cec_adap_unregister(cec->notifier, cec->adap);
err_delete_adap:
	cec_delete_adapter(cec->adap);
err_gpio:
	if (cec->gdev) {
		gpio_device_put(cec->gdev);
		cec->gdev = NULL;
	}
	return ret;
}

static void it8566_cec_remove(struct i2c_client *client)
{
	struct it8566_cec *cec = i2c_get_clientdata(client);

	disable_irq(cec->irq);
	cancel_work_sync(&cec->tx_work);

	if (cec->notifier)
		cec_notifier_cec_adap_unregister(cec->notifier, cec->adap);
	cec_unregister_adapter(cec->adap);

	if (cec->gdev) {
		gpio_device_put(cec->gdev);
		cec->gdev = NULL;
	}
}

static const struct i2c_device_id it8566_cec_id[] = {
	{ IT8566_DRV_NAME, 0 },
	{ "it8566-cec", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, it8566_cec_id);

#ifdef CONFIG_ACPI
static const struct acpi_device_id it8566_cec_acpi_match[] = {
	{ "ITE8566", 0 },
	{ }
};
MODULE_DEVICE_TABLE(acpi, it8566_cec_acpi_match);
#endif

static struct i2c_driver it8566_cec_driver = {
	.driver = {
		.name = IT8566_DRV_NAME,
		.acpi_match_table = ACPI_PTR(it8566_cec_acpi_match),
	},
	.probe = it8566_cec_probe,
	.remove = it8566_cec_remove,
	.id_table = it8566_cec_id,
};

struct it8566_find_i2c_ctx {
	struct i2c_adapter *adap;
	bool already_present;
};

static int it8566_check_existing_client(struct device *dev, void *data)
{
	struct it8566_find_i2c_ctx *ctx = data;
	struct i2c_client *client = i2c_verify_client(dev);

	if (client && client->addr == (u16)i2c_addr)
		ctx->already_present = true;
	return 0;
}

static int it8566_find_mrfld_i2c1(struct device *dev, void *data)
{
	struct it8566_find_i2c_ctx *ctx = data;
	struct i2c_adapter *adap = i2c_verify_adapter(dev);
	struct device *parent;
	struct pci_dev *pdev;

	if (!adap)
		return 0;

	parent = adap->dev.parent;
	if (!parent || !dev_is_pci(parent))
		return 0;

	pdev = to_pci_dev(parent);
	if (pdev->vendor == PCI_VENDOR_ID_INTEL &&
	    pdev->device == PCI_DEVICE_ID_MRFLD_I2C &&
	    pdev->devfn == PCI_DEVFN_MRFLD_I2C1) {
		ctx->adap = adap;
		device_for_each_child(&adap->dev, ctx, it8566_check_existing_client);
		return 1;
	}
	return 0;
}

static int __init it8566_cec_module_init(void)
{
	struct it8566_find_i2c_ctx ctx = { };
	int ret;

	ret = i2c_add_driver(&it8566_cec_driver);
	if (ret)
		return ret;

	if (!auto_probe)
		return 0;

	i2c_for_each_dev(&ctx, it8566_find_mrfld_i2c1);
	if (ctx.adap && !ctx.already_present) {
		struct i2c_board_info info = { };

		strscpy(info.type, IT8566_DRV_NAME, sizeof(info.type));
		info.addr = (u16)i2c_addr;
		it8566_auto_client = i2c_new_client_device(ctx.adap, &info);
		if (IS_ERR(it8566_auto_client)) {
			pr_warn(IT8566_DRV_NAME ": auto-instantiate at 0x%02x failed: %ld\n",
				i2c_addr, PTR_ERR(it8566_auto_client));
			it8566_auto_client = NULL;
		}
	}

	return 0;
}

static void __exit it8566_cec_module_exit(void)
{
	if (it8566_auto_client) {
		i2c_unregister_device(it8566_auto_client);
		it8566_auto_client = NULL;
	}
	i2c_del_driver(&it8566_cec_driver);
}

module_init(it8566_cec_module_init);
module_exit(it8566_cec_module_exit);

MODULE_AUTHOR("Nexus Player Mainline Linux Project");
MODULE_DESCRIPTION("ASUS/Google Nexus Player (fugu) ITE IT8566 HDMI-CEC Driver");
MODULE_LICENSE("Dual MIT/GPL");
