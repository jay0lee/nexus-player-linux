// SPDX-License-Identifier: GPL-2.0-only OR MIT
/*
 * fugu_led.c - Front White Status LED Driver for ASUS/Google Nexus Player (fugu).
 *
 * The Nexus Player's front white LED is controlled by the Intel Shady Cove PMIC
 * charger-LED block accessed over Intel Moorefield SCU IPC (00:13.0):
 *   - 0x53 (CHRLEDCTRL): BIT(1) enable, bits [3:2] current level, bits [5:4] blink freq
 *   - 0x54 (CHRLEDFSM):  bits [2:1] hardware lighting effect (steady / breathing / blink)
 *   - 0x55 (CHRLEDPWM):  8-bit PWM duty cycle
 *
 * Exposes standard Linux LED class device:
 *   /sys/class/leds/fugu:white:status/{brightness,trigger,pwm,effect,freq}
 */

#include <linux/bitops.h>
#include <linux/device.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/leds.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/pci.h>
#include <linux/platform_data/x86/intel_scu_ipc.h>
#include <linux/platform_device.h>
#include <linux/sysfs.h>

#define FUGU_LED_DRV_NAME		"fugu_led"

/* Shady Cove PMIC Charger LED registers (via Intel SCU IPC) */
#define PMIC_CHRLEDCTRL_REG		0x53U
#define PMIC_CHRLEDFSM_REG		0x54U
#define PMIC_CHRLEDPWM_REG		0x55U

#define CHRLEDCTRL_EN			BIT(1)
#define CHRLEDCTRL_LEVEL_MASK		(BIT(3) | BIT(2))
#define CHRLEDCTRL_LEVEL_SHIFT		2U
#define CHRLEDCTRL_FREQ_MASK		(BIT(5) | BIT(4))
#define CHRLEDCTRL_FREQ_SHIFT		4U

#define CHRLEDFSM_EFFECT_MASK		(BIT(2) | BIT(1))
#define CHRLEDFSM_EFFECT_SHIFT		1U

struct fugu_led_data {
	struct intel_scu_ipc_dev *scu;
	struct led_classdev cdev;
	struct mutex lock;
	enum led_brightness cached_brightness;
};

static u8 fugu_brightness_to_level(enum led_brightness value)
{
	/*
	 * Matches ASUS fugu PMIC current-step mapping:
	 *   1..49   -> level 1 (dim)
	 *   50..149 -> level 2 (medium)
	 *   150..199-> level 3 (bright)
	 *   200..255-> level 0 (full / max current in Shady Cove HW)
	 */
	if (value < 50)
		return 1;
	if (value < 150)
		return 2;
	if (value < 200)
		return 3;
	return 0;
}

static int fugu_led_set_blocking(struct led_classdev *cdev,
				 enum led_brightness value)
{
	struct fugu_led_data *led = container_of(cdev, struct fugu_led_data, cdev);
	u8 ctrl_val, ctrl_mask;
	int ret;

	mutex_lock(&led->lock);

	if (value == LED_OFF) {
		ret = intel_scu_ipc_dev_update(led->scu, PMIC_CHRLEDCTRL_REG,
					       0, CHRLEDCTRL_EN);
		if (!ret)
			led->cached_brightness = LED_OFF;
		mutex_unlock(&led->lock);
		return ret;
	}

	ctrl_mask = CHRLEDCTRL_EN | CHRLEDCTRL_LEVEL_MASK;
	ctrl_val = CHRLEDCTRL_EN |
		   ((fugu_brightness_to_level(value) << CHRLEDCTRL_LEVEL_SHIFT) &
		    CHRLEDCTRL_LEVEL_MASK);

	ret = intel_scu_ipc_dev_iowrite8(led->scu, PMIC_CHRLEDPWM_REG,
					 (u8)min_t(unsigned int, value, 255U));
	if (ret)
		goto out_unlock;

	ret = intel_scu_ipc_dev_update(led->scu, PMIC_CHRLEDCTRL_REG,
				       ctrl_val, ctrl_mask);
	if (!ret)
		led->cached_brightness = value;

out_unlock:
	mutex_unlock(&led->lock);
	return ret;
}

static enum led_brightness fugu_led_get(struct led_classdev *cdev)
{
	struct fugu_led_data *led = container_of(cdev, struct fugu_led_data, cdev);
	u8 ctrl = 0, pwm = 0;

	mutex_lock(&led->lock);
	if (intel_scu_ipc_dev_ioread8(led->scu, PMIC_CHRLEDCTRL_REG, &ctrl) == 0) {
		if (!(ctrl & CHRLEDCTRL_EN)) {
			led->cached_brightness = LED_OFF;
		} else if (led->cached_brightness == LED_OFF) {
			if (intel_scu_ipc_dev_ioread8(led->scu, PMIC_CHRLEDPWM_REG, &pwm) == 0 && pwm)
				led->cached_brightness = pwm;
			else
				led->cached_brightness = LED_FULL;
		}
	}
	mutex_unlock(&led->lock);

	return led->cached_brightness;
}

static ssize_t freq_show(struct device *dev, struct device_attribute *attr,
			 char *buf)
{
	struct led_classdev *cdev = dev_get_drvdata(dev);
	struct fugu_led_data *led = container_of(cdev, struct fugu_led_data, cdev);
	u8 ctrl = 0;
	int ret;

	mutex_lock(&led->lock);
	ret = intel_scu_ipc_dev_ioread8(led->scu, PMIC_CHRLEDCTRL_REG, &ctrl);
	mutex_unlock(&led->lock);
	if (ret)
		return ret;

	return sysfs_emit(buf, "%u\n",
			  (unsigned int)((ctrl & CHRLEDCTRL_FREQ_MASK) >> CHRLEDCTRL_FREQ_SHIFT));
}

static ssize_t freq_store(struct device *dev, struct device_attribute *attr,
			  const char *buf, size_t count)
{
	struct led_classdev *cdev = dev_get_drvdata(dev);
	struct fugu_led_data *led = container_of(cdev, struct fugu_led_data, cdev);
	u8 val;
	int ret;

	ret = kstrtou8(buf, 0, &val);
	if (ret)
		return ret;
	if (val > 3)
		return -EINVAL;

	mutex_lock(&led->lock);
	ret = intel_scu_ipc_dev_update(led->scu, PMIC_CHRLEDCTRL_REG,
				       (val << CHRLEDCTRL_FREQ_SHIFT) & CHRLEDCTRL_FREQ_MASK,
				       CHRLEDCTRL_FREQ_MASK);
	mutex_unlock(&led->lock);

	return ret ? ret : count;
}
static DEVICE_ATTR_RW(freq);

static ssize_t effect_show(struct device *dev, struct device_attribute *attr,
			   char *buf)
{
	struct led_classdev *cdev = dev_get_drvdata(dev);
	struct fugu_led_data *led = container_of(cdev, struct fugu_led_data, cdev);
	u8 fsm = 0;
	int ret;

	mutex_lock(&led->lock);
	ret = intel_scu_ipc_dev_ioread8(led->scu, PMIC_CHRLEDFSM_REG, &fsm);
	mutex_unlock(&led->lock);
	if (ret)
		return ret;

	return sysfs_emit(buf, "%u\n",
			  (unsigned int)((fsm & CHRLEDFSM_EFFECT_MASK) >> CHRLEDFSM_EFFECT_SHIFT));
}

static ssize_t effect_store(struct device *dev, struct device_attribute *attr,
			    const char *buf, size_t count)
{
	struct led_classdev *cdev = dev_get_drvdata(dev);
	struct fugu_led_data *led = container_of(cdev, struct fugu_led_data, cdev);
	u8 val;
	int ret;

	ret = kstrtou8(buf, 0, &val);
	if (ret)
		return ret;
	if (val > 3)
		return -EINVAL;

	mutex_lock(&led->lock);
	ret = intel_scu_ipc_dev_update(led->scu, PMIC_CHRLEDFSM_REG,
				       (val << CHRLEDFSM_EFFECT_SHIFT) & CHRLEDFSM_EFFECT_MASK,
				       CHRLEDFSM_EFFECT_MASK);
	mutex_unlock(&led->lock);

	return ret ? ret : count;
}
static DEVICE_ATTR_RW(effect);

static ssize_t pwm_show(struct device *dev, struct device_attribute *attr,
			char *buf)
{
	struct led_classdev *cdev = dev_get_drvdata(dev);
	struct fugu_led_data *led = container_of(cdev, struct fugu_led_data, cdev);
	u8 pwm = 0;
	int ret;

	mutex_lock(&led->lock);
	ret = intel_scu_ipc_dev_ioread8(led->scu, PMIC_CHRLEDPWM_REG, &pwm);
	mutex_unlock(&led->lock);
	if (ret)
		return ret;

	return sysfs_emit(buf, "%u\n", pwm);
}

static ssize_t pwm_store(struct device *dev, struct device_attribute *attr,
			 const char *buf, size_t count)
{
	struct led_classdev *cdev = dev_get_drvdata(dev);
	struct fugu_led_data *led = container_of(cdev, struct fugu_led_data, cdev);
	u8 val;
	int ret;

	ret = kstrtou8(buf, 0, &val);
	if (ret)
		return ret;

	mutex_lock(&led->lock);
	ret = intel_scu_ipc_dev_iowrite8(led->scu, PMIC_CHRLEDPWM_REG, val);
	mutex_unlock(&led->lock);

	return ret ? ret : count;
}
static DEVICE_ATTR_RW(pwm);

static struct attribute *fugu_led_attrs[] = {
	&dev_attr_freq.attr,
	&dev_attr_effect.attr,
	&dev_attr_pwm.attr,
	NULL
};
ATTRIBUTE_GROUPS(fugu_led);

static struct platform_device *fugu_led_pdev;

static int fugu_led_probe(struct platform_device *pdev)
{
	struct fugu_led_data *led;
	u8 ctrl = 0, fsm = 0, pwm = 0;
	int ret;

	led = devm_kzalloc(&pdev->dev, sizeof(*led), GFP_KERNEL);
	if (!led)
		return -ENOMEM;

	led->scu = devm_intel_scu_ipc_dev_get(&pdev->dev);
	if (!led->scu)
		return -EPROBE_DEFER;

	mutex_init(&led->lock);

	ret = intel_scu_ipc_dev_ioread8(led->scu, PMIC_CHRLEDCTRL_REG, &ctrl);
	if (ret) {
		dev_err(&pdev->dev, "Failed to read PMIC CHRLEDCTRL (0x53): %d\n", ret);
		return ret;
	}
	intel_scu_ipc_dev_ioread8(led->scu, PMIC_CHRLEDFSM_REG, &fsm);
	intel_scu_ipc_dev_ioread8(led->scu, PMIC_CHRLEDPWM_REG, &pwm);

	led->cached_brightness = (ctrl & CHRLEDCTRL_EN) ? (pwm ? pwm : LED_FULL) : LED_OFF;

	led->cdev.name = "fugu:white:status";
	led->cdev.max_brightness = LED_FULL;
	led->cdev.brightness = led->cached_brightness;
	led->cdev.brightness_set_blocking = fugu_led_set_blocking;
	led->cdev.brightness_get = fugu_led_get;
	led->cdev.groups = fugu_led_groups;

	ret = devm_led_classdev_register(&pdev->dev, &led->cdev);
	if (ret) {
		dev_err(&pdev->dev, "Failed to register LED class device: %d\n", ret);
		return ret;
	}

	platform_set_drvdata(pdev, led);
	dev_info(&pdev->dev,
		 "Nexus Player front white LED ready (/sys/class/leds/%s, CTRL=0x%02x FSM=0x%02x PWM=0x%02x)\n",
		 led->cdev.name, ctrl, fsm, pwm);
	return 0;
}

static struct platform_driver fugu_led_driver = {
	.driver = {
		.name = FUGU_LED_DRV_NAME,
	},
	.probe = fugu_led_probe,
};

static bool fugu_has_moorefield_scu(void)
{
	struct pci_dev *scu_pci;

	/* Intel Moorefield SCU IPC PCI device is 8086:11a0 at 00:13.0 */
	scu_pci = pci_get_device(PCI_VENDOR_ID_INTEL, 0x11a0, NULL);
	if (!scu_pci)
		return false;
	pci_dev_put(scu_pci);
	return true;
}

static int __init fugu_led_module_init(void)
{
	int ret;

	if (!fugu_has_moorefield_scu())
		return -ENODEV;

	ret = platform_driver_register(&fugu_led_driver);
	if (ret)
		return ret;

	fugu_led_pdev = platform_device_register_simple(FUGU_LED_DRV_NAME, -1, NULL, 0);
	if (IS_ERR(fugu_led_pdev)) {
		ret = PTR_ERR(fugu_led_pdev);
		fugu_led_pdev = NULL;
		platform_driver_unregister(&fugu_led_driver);
		return ret;
	}

	return 0;
}

static void __exit fugu_led_module_exit(void)
{
	platform_device_unregister(fugu_led_pdev);
	platform_driver_unregister(&fugu_led_driver);
}

module_init(fugu_led_module_init);
module_exit(fugu_led_module_exit);

MODULE_AUTHOR("Nexus Player Mainline Linux Project");
MODULE_DESCRIPTION("ASUS/Google Nexus Player (fugu) Shady Cove PMIC Front White LED Driver");
MODULE_LICENSE("Dual MIT/GPL");
