// SPDX-License-Identifier: GPL-2.0-only
/* Hardware monitoring: read-only bridge to the initialized SoC sensor. */
#include <linux/device.h>
#include <linux/clk.h>
#include <linux/err.h>
#include <linux/hwmon.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/io.h>
#include <linux/math64.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/slab.h>

struct rtl9607c_hwmon {
	struct clk *cpu_clock;
};

static void put_cpu_clock(void *clock)
{
	clk_put(clock);
}

/* Read the hardware-backed CCF rate, including runtime transitions. */
static ssize_t cpu_frequency_khz_show(struct device *dev,
				    struct device_attribute *attr, char *buf)
{
	struct rtl9607c_hwmon *data = dev_get_drvdata(dev);
	unsigned long hz;

	if (!data->cpu_clock)
		return -EAGAIN;
	hz = clk_get_rate(data->cpu_clock);
	if (!hz || hz > 2000000000UL)
		return -ERANGE;
	return sysfs_emit(buf, "%lu\n", hz / 1000);
}
static DEVICE_ATTR_RO(cpu_frequency_khz);
/* Gen2 OCP1 is independent of Linux policy0. A programmed selector
 * survives reset of the auxiliary processor, so check enable first.
 * Report a configured clock only. It cannot indicate utilization.
 */
static ssize_t rlx5281_clock_khz_show(struct device *dev,
				      struct device_attribute *attr, char *buf)
{
	u32 pll, cmu, khz;

	if (!(__raw_readl((void __iomem *)0xb8000044) & BIT(5)))
		return sysfs_emit(buf, "0\n");
	if (!(__raw_readl((void __iomem *)0xb8000204) & BIT(5)))
		return -ENODATA;
	pll = __raw_readl((void __iomem *)0xb8000200);
	cmu = __raw_readl((void __iomem *)0xb8000390);
	khz = (((pll >> 8) & 0x3f) + 2) * 25000;
	if (cmu & 3)
		khz >>= (cmu >> 4) & 7;
	return sysfs_emit(buf, "%u\n", khz);
}
static DEVICE_ATTR_RO(rlx5281_clock_khz);
static struct attribute *clock_attrs[] = {
	&dev_attr_cpu_frequency_khz.attr,
	&dev_attr_rlx5281_clock_khz.attr,
	NULL
};
static const struct attribute_group clock_group = { .attrs = clock_attrs };
static const struct attribute_group *clock_groups[] = { &clock_group, NULL };

/* The DAL checks switch_init before touching hardware; unlike the public
 * mapper dispatch it also remains safe before SDK initialization completes. */
extern int dal_dal9607c_switch_thermal_get(int *integer, int *fraction);

static umode_t phoebus_visible(const void *data, enum hwmon_sensor_types type,
			      u32 attr, int channel)
{
	return type == hwmon_temp &&
		(attr == hwmon_temp_input || attr == hwmon_temp_label) ? 0444 : 0;
}

static int phoebus_read(struct device *dev, enum hwmon_sensor_types type,
			u32 attr, int channel, long *value)
{
	int integer, fraction;
	s64 micro;

	if (type != hwmon_temp || attr != hwmon_temp_input || channel)
		return -EOPNOTSUPP;
	if (dal_dal9607c_switch_thermal_get(&integer, &fraction))
		return -EAGAIN;
	micro = (s64)integer * 1000000 + fraction;
	if (micro < -100000000 || micro > 250000000)
		return -ERANGE;
	*value = div_s64(micro, 1000);
	return 0;
}

static int phoebus_read_string(struct device *dev, enum hwmon_sensor_types type,
			       u32 attr, int channel, const char **value)
{
	if (type != hwmon_temp || attr != hwmon_temp_label || channel)
		return -EOPNOTSUPP;
	*value = "SoC Temperature";
	return 0;
}

static const struct hwmon_ops phoebus_ops = {
	.is_visible = phoebus_visible,
	.read = phoebus_read,
	.read_string = phoebus_read_string,
};
static const struct hwmon_channel_info * const phoebus_info[] = {
	HWMON_CHANNEL_INFO(chip, HWMON_C_REGISTER_TZ),
	HWMON_CHANNEL_INFO(temp, HWMON_T_INPUT | HWMON_T_LABEL),
	NULL,
};
static const struct hwmon_chip_info phoebus_chip = {
	.ops = &phoebus_ops,
	.info = phoebus_info,
};

static int phoebus_hwmon_probe(struct platform_device *pdev)
{
	struct device *dev;
	struct rtl9607c_hwmon *data;
	struct device_node *node;
	struct of_phandle_args spec = { .args_count = 1, .args = { 0 } };
	int ret;

	data = devm_kzalloc(&pdev->dev, sizeof(*data), GFP_KERNEL);
	if (!data)
		return -ENOMEM;
	node = of_find_compatible_node(NULL, NULL, "rtk,apro-ocpclk");
	if (node) {
		spec.np = node;
		data->cpu_clock = of_clk_get_from_provider(&spec);
		of_node_put(node);
		if (IS_ERR(data->cpu_clock)) {
			data->cpu_clock = NULL;
		} else {
			ret = devm_add_action_or_reset(&pdev->dev, put_cpu_clock,
						     data->cpu_clock);
			if (ret)
				return ret;
		}
	}

	dev = devm_hwmon_device_register_with_info(&pdev->dev, "rtl9607c", data,
						 &phoebus_chip, clock_groups);
	if (IS_ERR(dev))
		return dev_err_probe(&pdev->dev, PTR_ERR(dev),
				     "cannot register SoC temperature sensor\n");

	dev_info(&pdev->dev, "read-only SoC temperature sensor registered\n");
	return 0;
}

static const struct of_device_id rtl9607c_hwmon_match[] = {
	{ .compatible = "realtek,rtl9607c-thermal" },
	{ }
};

static struct platform_driver phoebus_hwmon_driver = {
	.probe = phoebus_hwmon_probe,
	.driver = {
		.name = "rtl9607c-hwmon",
		.of_match_table = rtl9607c_hwmon_match,
	},
};

static int __init phoebus_hwmon_init(void)
{
	struct platform_device *pdev;
	struct device_node *np;

	np = of_find_compatible_node(NULL, NULL, "realtek,rtl9607c-thermal");
	if (np) {
		of_node_put(np);
		return platform_driver_register(&phoebus_hwmon_driver);
	}

	/* The platform bundle provides the mandatory hwmon parent and binds
	 * synchronously, unwinding both device and driver on probe failure.
	 * Do not read the DAL here: SDK initialization may still be pending.
	 */
	pdev = platform_create_bundle(&phoebus_hwmon_driver,
				     phoebus_hwmon_probe, NULL, 0, NULL, 0);
	if (IS_ERR(pdev)) {
		pr_err("phoebus-hwmon: registration failed: %ld\n", PTR_ERR(pdev));
		return PTR_ERR(pdev);
	}
	return 0;
}
late_initcall(phoebus_hwmon_init);
