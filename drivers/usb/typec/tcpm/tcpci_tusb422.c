// SPDX-License-Identifier: GPL-2.0
/*
 * TI TUSB422 USB Type-C port controller (TCPCI) glue
 *
 * The TUSB422 implements the standard TCPCI register set. On boards where
 * VBUS is sourced by an external OTG boost (e.g. the PMI8950 charger) the
 * TCPC itself cannot switch it, so VBUS is controlled through a "vbus"
 * regulator instead.
 */

#include <linux/kernel.h>
#include <linux/bitfield.h>
#include <linux/bits.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <linux/usb/tcpci.h>
#include <linux/usb/tcpm.h>

#define TUSB422_VID			0x0451
#define TUSB422_PID			0x0422

#define TUSB422_REG_INT_STATUS		0x90
#define TUSB422_INT_MASK_ALL		0x1d
#define TUSB422_REG_INT_MASK		0x91
#define TUSB422_REG_OTSD_CTRL		0x99
#define TUSB422_OTSD1_EN		BIT(0)

struct tusb422_chip {
	struct tcpci_data data;
	struct tcpci *tcpci;
	struct device *dev;
	struct regulator *vbus;
	bool src_en;
};

static const struct regmap_config tusb422_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = 0xff,
};

static inline struct tusb422_chip *tdata_to_tusb422(struct tcpci_data *tdata)
{
	return container_of(tdata, struct tusb422_chip, data);
}

static int tusb422_init(struct tcpci *tcpci, struct tcpci_data *tdata)
{
	struct regmap *regmap = tdata->regmap;
	int ret;

	/* thermal shutdown protection, as done by the vendor driver */
	ret = regmap_write(regmap, TUSB422_REG_OTSD_CTRL, TUSB422_OTSD1_EN);
	if (ret)
		return ret;

	/* vendor interrupts are not used; mask and clear them */
	ret = regmap_write(regmap, TUSB422_REG_INT_MASK, 0);
	if (ret)
		return ret;

	return regmap_write(regmap, TUSB422_REG_INT_STATUS, TUSB422_INT_MASK_ALL);
}

static int tusb422_set_vbus(struct tcpci *tcpci, struct tcpci_data *tdata,
			    bool src, bool snk)
{
	struct tusb422_chip *chip = tdata_to_tusb422(tdata);
	int ret;

	if (chip->src_en == src)
		return 0;

	if (src)
		ret = regulator_enable(chip->vbus);
	else
		ret = regulator_disable(chip->vbus);

	if (!ret)
		chip->src_en = src;

	return ret;
}

static irqreturn_t tusb422_irq(int irq, void *dev_id)
{
	struct tusb422_chip *chip = dev_id;

	return tcpci_irq(chip->tcpci);
}

static int tusb422_check_id(struct tusb422_chip *chip)
{
	unsigned int lo, hi;
	u16 vid, pid;
	int ret;

	ret = regmap_read(chip->data.regmap, TCPC_VENDOR_ID, &lo);
	if (!ret)
		ret = regmap_read(chip->data.regmap, TCPC_VENDOR_ID + 1, &hi);
	if (ret)
		return ret;
	vid = lo | hi << 8;

	ret = regmap_read(chip->data.regmap, TCPC_PRODUCT_ID, &lo);
	if (!ret)
		ret = regmap_read(chip->data.regmap, TCPC_PRODUCT_ID + 1, &hi);
	if (ret)
		return ret;
	pid = lo | hi << 8;

	if (vid != TUSB422_VID || pid != TUSB422_PID)
		return dev_err_probe(chip->dev, -ENODEV,
				     "unexpected VID/PID %04x:%04x\n", vid, pid);

	return 0;
}

static int tusb422_probe(struct i2c_client *client)
{
	struct tusb422_chip *chip;
	const __le16 alert_mask = cpu_to_le16(TCPC_ALERT_TX_SUCCESS |
					      TCPC_ALERT_TX_FAILED |
					      TCPC_ALERT_TX_DISCARDED |
					      TCPC_ALERT_RX_STATUS |
					      TCPC_ALERT_RX_HARD_RST |
					      TCPC_ALERT_CC_STATUS |
					      TCPC_ALERT_POWER_STATUS);
	u16 mask = 0;
	int ret;

	chip = devm_kzalloc(&client->dev, sizeof(*chip), GFP_KERNEL);
	if (!chip)
		return -ENOMEM;

	chip->dev = &client->dev;
	i2c_set_clientdata(client, chip);

	chip->data.regmap = devm_regmap_init_i2c(client, &tusb422_regmap_config);
	if (IS_ERR(chip->data.regmap))
		return PTR_ERR(chip->data.regmap);

	ret = tusb422_check_id(chip);
	if (ret)
		return ret;

	/* disable chip interrupts before requesting the irq */
	ret = regmap_raw_write(chip->data.regmap, TCPC_ALERT_MASK, &mask,
			       sizeof(mask));
	if (ret)
		return ret;

	chip->vbus = devm_regulator_get(chip->dev, "vbus");
	if (IS_ERR(chip->vbus))
		return PTR_ERR(chip->vbus);

	chip->data.init = tusb422_init;
	chip->data.set_vbus = tusb422_set_vbus;

	chip->tcpci = tcpci_register_port(chip->dev, &chip->data);
	if (IS_ERR(chip->tcpci))
		return PTR_ERR(chip->tcpci);

	ret = devm_request_threaded_irq(chip->dev, client->irq, NULL,
					tusb422_irq, IRQF_ONESHOT,
					dev_name(chip->dev), chip);
	if (ret) {
		tcpci_unregister_port(chip->tcpci);
		return ret;
	}

	/*
	 * Unmask the chip interrupts only now that the handler is installed;
	 * the TCPCI core no longer does this in its init callback.
	 */
	ret = regmap_raw_write(chip->data.regmap, TCPC_ALERT_MASK, &alert_mask,
			       sizeof(alert_mask));
	if (ret) {
		tcpci_unregister_port(chip->tcpci);
		return ret;
	}

	enable_irq_wake(client->irq);

	return 0;
}

static void tusb422_remove(struct i2c_client *client)
{
	struct tusb422_chip *chip = i2c_get_clientdata(client);

	tcpci_unregister_port(chip->tcpci);
	if (chip->src_en)
		regulator_disable(chip->vbus);
}

static void tusb422_shutdown(struct i2c_client *client)
{
	struct tusb422_chip *chip = i2c_get_clientdata(client);

	/*
	 * Only for power-off: with a restart the port must stay as it is, otherwise the
	 * TB-8704F powers off instead of rebooting (seen 2026-12-06).
	 */
	if (system_state != SYSTEM_POWER_OFF && system_state != SYSTEM_HALT)
		return;

	disable_irq(client->irq);

	/*
	 * Hand the port over as a plain sink with VBUS off, like at power-on,
	 * so that the bootloader finds a normal USB device port.
	 */
	if (chip->src_en) {
		regulator_disable(chip->vbus);
		chip->src_en = false;
	}
	regmap_write(chip->data.regmap, TCPC_ROLE_CTRL,
		     FIELD_PREP(TCPC_ROLE_CTRL_CC1, TCPC_ROLE_CTRL_CC_RD) |
		     FIELD_PREP(TCPC_ROLE_CTRL_CC2, TCPC_ROLE_CTRL_CC_RD));
}

static const struct i2c_device_id tusb422_id[] = {
	{ "tusb422" },
	{ }
};
MODULE_DEVICE_TABLE(i2c, tusb422_id);

static const struct of_device_id tusb422_of_match[] = {
	{ .compatible = "ti,tusb422" },
	{ }
};
MODULE_DEVICE_TABLE(of, tusb422_of_match);

static struct i2c_driver tusb422_i2c_driver = {
	.driver = {
		.name = "tusb422",
		.of_match_table = tusb422_of_match,
	},
	.probe = tusb422_probe,
	.remove = tusb422_remove,
	.shutdown = tusb422_shutdown,
	.id_table = tusb422_id,
};
module_i2c_driver(tusb422_i2c_driver);

MODULE_DESCRIPTION("TI TUSB422 USB Type-C port controller driver");
MODULE_LICENSE("GPL");
