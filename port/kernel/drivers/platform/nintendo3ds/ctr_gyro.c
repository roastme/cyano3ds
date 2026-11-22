// SPDX-License-Identifier: GPL-2.0
/*
 * ctr_gyro.c - InvenSense ITG-1010 gyroscope on the New Nintendo 3DS
 *
 * The New 3DS gyroscope sits on I2C bus 2 (0x10148000, the IR/gyro bus).  Its
 * 7-bit address is set by the AD0 pin: 0x69 (AD0 high, GBATEK "2:D2h") or
 * 0x68 (AD0 low, GBATEK "2:D0h"); Nintendo used both across the New 3DS
 * family, so the driver probes the other address when the DT one does not
 * answer.  It is an InvenSense ITG-1010, which
 * is *not* register compatible with the ITG-3200/ITG-3270 used by the Old
 * 3DS: the output registers are at 0x43..0x48 instead of 0x1d..0x22 and
 * WHO_AM_I is at 0x75 instead of 0x00.  The mainline itg3200 driver
 * therefore cannot bind to it; this driver is the small IIO wrapper the
 * Android sensors HAL reads through sysfs.
 *
 * The sensor is exposed as a normal IIO angular-velocity device:
 *
 *   /sys/bus/iio/devices/iio:deviceN/in_anglvel_{x,y,z}_raw
 *   /sys/bus/iio/devices/iio:deviceN/in_anglvel_scale      (rad/s per LSB)
 *   /sys/bus/iio/devices/iio:deviceN/in_anglvel_en          (1 = powered)
 *
 * The userspace sensors HAL finds the device by its in_anglvel_* attributes,
 * so the IIO device number is irrelevant.
 *
 * The chip is configured for +/-2000 deg/s (FS_SEL=3), the DLPF at 42 Hz and
 * a 100 Hz sample rate.  The driver leaves the sensor asleep after probe and
 * wakes it when the HAL writes 1 to in_anglvel_en.
 */

#define DRIVER_NAME "3ds-gyro"
#define pr_fmt(fmt) DRIVER_NAME ": " fmt

#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/slab.h>
#include <linux/string.h>

#include <linux/iio/iio.h>

#define CTR_GYRO_REG_SMPLRT_DIV		0x19
#define CTR_GYRO_REG_CONFIG		0x1a
#define CTR_GYRO_REG_GYRO_CONFIG	0x1b
#define CTR_GYRO_REG_GYRO_XOUT_H	0x43
#define CTR_GYRO_REG_PWR_MGMT_1		0x6b
#define CTR_GYRO_REG_PWR_MGMT_2		0x6c
#define CTR_GYRO_REG_WHO_AM_I		0x75

#define CTR_GYRO_WHO_AM_I		0x68

/* 7-bit addresses, selected by the AD0 strap (the WHO_AM_I byte is 0x68 at
 * either address and does not report it). */
#define CTR_GYRO_ADDR			0x69
#define CTR_GYRO_ADDR_ALT		0x68

#define CTR_GYRO_PWR_RESET		BIT(7)
#define CTR_GYRO_PWR_SLEEP		BIT(6)
#define CTR_GYRO_PWR_CLKSEL_PLL		0x01	/* PLL with X gyro reference */

#define CTR_GYRO_PWR2_STBY_ALL		0x07

/* FS_SEL = 3: +/-2000 deg/s, 16.4 LSB/(deg/s) */
#define CTR_GYRO_GYRO_CONFIG_2000DPS	(3 << 3)
/* DLPF_CFG = 3: 42 Hz output filter, 1 kHz internal sample rate */
#define CTR_GYRO_CONFIG_DLPF_42HZ	3
/* 1 kHz / (9 + 1) = 100 Hz */
#define CTR_GYRO_SMPLRT_DIV_100HZ	9

/*
 * 2000 deg/s / 32768 = 0.06103515625 deg/s per LSB, in rad/s:
 * 0.06103515625 * pi / 180 = 0.001065264... rad/s
 */
#define CTR_GYRO_SCALE_NANO		1065264

struct ctr_gyro {
	struct i2c_client *client;
	struct mutex lock;		/* register access + enabled state */
	bool enabled;
	bool resume_enabled;		/* was enabled before system suspend */
};

static int ctr_gyro_read_addr(struct i2c_adapter *adap, u16 addr, u16 flags,
			      u8 reg, void *buf, int len)
{
	struct i2c_msg msgs[2] = {
		{
			.addr = addr,
			.flags = flags,
			.len = 1,
			.buf = (char *)&reg,
		},
		{
			.addr = addr,
			.flags = flags | I2C_M_RD,
			.len = len,
			.buf = (char *)buf,
		},
	};
	int ret;

	ret = i2c_transfer(adap, msgs, ARRAY_SIZE(msgs));
	if (ret == ARRAY_SIZE(msgs))
		return 0;
	if (ret < 0)
		return ret;
	return -EIO;
}

static int ctr_gyro_read(struct i2c_client *client, u8 reg, void *buf, int len)
{
	return ctr_gyro_read_addr(client->adapter, client->addr,
				  client->flags, reg, buf, len);
}

static int ctr_gyro_write(struct i2c_client *client, u8 reg, u8 val)
{
	u8 buf[2] = { reg, val };
	struct i2c_msg msg = {
		.addr = client->addr,
		.flags = client->flags,
		.len = sizeof(buf),
		.buf = (char *)buf,
	};
	int ret;

	ret = i2c_transfer(client->adapter, &msg, 1);
	if (ret == 1)
		return 0;
	if (ret < 0)
		return ret;
	return -EIO;
}

/* 0 when an ITG-1010 answered at @addr; -ENODEV for something else there. */
static int ctr_gyro_detect(struct i2c_adapter *adap, u16 addr, u16 flags,
			   u8 *whoami)
{
	int ret = ctr_gyro_read_addr(adap, addr, flags,
				     CTR_GYRO_REG_WHO_AM_I, whoami, 1);

	if (ret)
		return ret;
	return *whoami == CTR_GYRO_WHO_AM_I ? 0 : -ENODEV;
}

static int ctr_gyro_set_power(struct ctr_gyro *gyro, bool on)
{
	int ret;

	if (on) {
		/*
		 * The datasheet says all three axes must be enabled at once,
		 * so clear the standby bits before selecting the PLL clock.
		 */
		ret = ctr_gyro_write(gyro->client, CTR_GYRO_REG_PWR_MGMT_2, 0);
		if (ret)
			return ret;
		ret = ctr_gyro_write(gyro->client, CTR_GYRO_REG_PWR_MGMT_1,
				     CTR_GYRO_PWR_CLKSEL_PLL);
		if (ret)
			return ret;
		msleep(30);	/* PLL start-up */
	} else {
		/*
		 * Sleep before putting the axes in standby: standby with the
		 * gyro PLL as clock source leaves the chip without a clock.
		 */
		ret = ctr_gyro_write(gyro->client, CTR_GYRO_REG_PWR_MGMT_1,
				     CTR_GYRO_PWR_SLEEP);
		if (ret)
			return ret;
		ret = ctr_gyro_write(gyro->client, CTR_GYRO_REG_PWR_MGMT_2,
				     CTR_GYRO_PWR2_STBY_ALL);
		if (ret)
			return ret;
	}

	gyro->enabled = on;
	return 0;
}

/*
 * Reset and configure the chip.  Called once from probe (the caller has
 * already checked WHO_AM_I); the register settings survive the sleep/wake
 * sequence in ctr_gyro_set_power().
 */
static int ctr_gyro_configure(struct ctr_gyro *gyro)
{
	struct i2c_client *client = gyro->client;
	int ret;

	ret = ctr_gyro_write(client, CTR_GYRO_REG_PWR_MGMT_1,
			     CTR_GYRO_PWR_RESET);
	if (ret)
		return ret;
	msleep(100);

	/* Wake with the PLL running and all axes enabled. */
	ret = ctr_gyro_write(client, CTR_GYRO_REG_PWR_MGMT_1,
			     CTR_GYRO_PWR_CLKSEL_PLL);
	if (ret)
		return ret;
	ret = ctr_gyro_write(client, CTR_GYRO_REG_PWR_MGMT_2, 0);
	if (ret)
		return ret;
	ret = ctr_gyro_write(client, CTR_GYRO_REG_GYRO_CONFIG,
			     CTR_GYRO_GYRO_CONFIG_2000DPS);
	if (ret)
		return ret;
	ret = ctr_gyro_write(client, CTR_GYRO_REG_CONFIG,
			     CTR_GYRO_CONFIG_DLPF_42HZ);
	if (ret)
		return ret;
	ret = ctr_gyro_write(client, CTR_GYRO_REG_SMPLRT_DIV,
			     CTR_GYRO_SMPLRT_DIV_100HZ);
	if (ret)
		return ret;

	msleep(30);
	return 0;
}

static int ctr_gyro_read_xyz(struct ctr_gyro *gyro, s16 data[3])
{
	u8 raw[6];
	int i, ret;

	ret = ctr_gyro_read(gyro->client, CTR_GYRO_REG_GYRO_XOUT_H,
			    raw, sizeof(raw));
	if (ret)
		return ret;

	for (i = 0; i < 3; i++)
		data[i] = (s16)((raw[i * 2] << 8) | raw[i * 2 + 1]);
	return 0;
}

static int ctr_gyro_read_raw(struct iio_dev *indio_dev,
			     const struct iio_chan_spec *chan,
			     int *val, int *val2, long mask)
{
	struct ctr_gyro *gyro = iio_priv(indio_dev);
	s16 data[3];
	int ret;

	switch (mask) {
	case IIO_CHAN_INFO_RAW:
		mutex_lock(&gyro->lock);
		if (!gyro->enabled) {
			mutex_unlock(&gyro->lock);
			return -EBUSY;
		}
		ret = ctr_gyro_read_xyz(gyro, data);
		mutex_unlock(&gyro->lock);
		if (ret)
			return ret;
		*val = data[chan->address];
		return IIO_VAL_INT;

	case IIO_CHAN_INFO_SCALE:
		*val = 0;
		*val2 = CTR_GYRO_SCALE_NANO;
		return IIO_VAL_INT_PLUS_NANO;

	case IIO_CHAN_INFO_ENABLE:
		mutex_lock(&gyro->lock);
		*val = gyro->enabled;
		mutex_unlock(&gyro->lock);
		return IIO_VAL_INT;

	default:
		return -EINVAL;
	}
}

static int ctr_gyro_write_raw(struct iio_dev *indio_dev,
			      const struct iio_chan_spec *chan, int val,
			      int val2, long mask)
{
	struct ctr_gyro *gyro = iio_priv(indio_dev);
	int ret;

	if (mask != IIO_CHAN_INFO_ENABLE)
		return -EINVAL;

	mutex_lock(&gyro->lock);
	if (!!val == gyro->enabled)
		ret = 0;
	else
		ret = ctr_gyro_set_power(gyro, !!val);
	mutex_unlock(&gyro->lock);

	return ret;
}

#define CTR_GYRO_CHANNEL(_axis, _index)					\
	{								\
		.type = IIO_ANGL_VEL,					\
		.modified = 1,						\
		.channel2 = IIO_MOD_##_axis,				\
		.address = (_index),					\
		.scan_type = {						\
			.sign = 's',					\
			.realbits = 16,					\
			.storagebits = 16,				\
			.endianness = IIO_BE,				\
		},							\
		.info_mask_separate = BIT(IIO_CHAN_INFO_RAW),		\
		.info_mask_shared_by_type = BIT(IIO_CHAN_INFO_SCALE) |	\
					    BIT(IIO_CHAN_INFO_ENABLE),	\
	}

static const struct iio_chan_spec ctr_gyro_channels[] = {
	CTR_GYRO_CHANNEL(X, 0),
	CTR_GYRO_CHANNEL(Y, 1),
	CTR_GYRO_CHANNEL(Z, 2),
};

static const struct iio_info ctr_gyro_info = {
	.read_raw = ctr_gyro_read_raw,
	.write_raw = ctr_gyro_write_raw,
};

/*
 * The chip answers at 0x69 or 0x68 depending on the AD0 strap, but a DT node
 * can only name one address.  When this client's address does not answer,
 * look at the other one and, if the chip is there, ask the i2c core for a
 * client at that address: the core probes it and binds this driver to it, so
 * the whole setup runs against the right address.  Once is enough - the
 * client created here fails its own probe without recursing.
 */
static bool ctr_gyro_alt_probed;

static int ctr_gyro_try_alt_addr(struct i2c_client *client)
{
	struct i2c_board_info info;
	struct i2c_client *alt;
	u16 addr = client->addr == CTR_GYRO_ADDR ? CTR_GYRO_ADDR_ALT :
						   CTR_GYRO_ADDR;
	u8 whoami = 0;
	int ret;

	if (ctr_gyro_alt_probed ||
	    (client->addr != CTR_GYRO_ADDR && client->addr != CTR_GYRO_ADDR_ALT))
		return -ENODEV;
	ctr_gyro_alt_probed = true;

	ret = ctr_gyro_detect(client->adapter, addr, client->flags, &whoami);
	if (ret) {
		/*
		 * Something else may be answering: the Old 3DS gyro
		 * (ITG-3200/ITG-3270) keeps its WHO_AM_I in register 0x00, so
		 * reading that says whether this board needs the mainline
		 * itg3200 driver instead of this one.
		 */
		u8 id0 = 0;
		int err0 = ctr_gyro_read_addr(client->adapter, addr,
					      client->flags, 0x00, &id0, 1);

		if (ret == -ENODEV)
			dev_err(&client->dev,
				"0x%02x answers reg 0x75 = 0x%02x, not an ITG-1010\n",
				addr, whoami);
		else if (!err0)
			dev_err(&client->dev,
				"no ITG-1010 at 0x%02x or 0x%02x on bus %d; 0x%02x answers reg 0x00 = 0x%02x (0x68 = ITG-3200/3270, the Old 3DS gyro)\n",
				client->addr, addr, client->adapter->nr, addr, id0);
		else
			dev_err(&client->dev,
				"no ITG-1010 at 0x%02x or 0x%02x on bus %d (WHO_AM_I read at 0x%02x: %d)\n",
				client->addr, addr, client->adapter->nr, addr, ret);
		return ret;
	}

	memset(&info, 0, sizeof(info));
	info.addr = addr;
	strscpy(info.type, DRIVER_NAME, sizeof(info.type));
	alt = i2c_new_client_device(client->adapter, &info);
	if (IS_ERR(alt)) {
		dev_err(&client->dev, "cannot add a client at 0x%02x: %ld\n",
			addr, PTR_ERR(alt));
		return PTR_ERR(alt);
	}

	dev_info(&client->dev,
		 "ITG-1010 answers at 0x%02x, not 0x%02x: using 0x%02x (AD0 strap)\n",
		 addr, client->addr, addr);
	return -ENODEV;
}

static int ctr_gyro_probe(struct i2c_client *client,
			  const struct i2c_device_id *id)
{
	struct ctr_gyro *gyro;
	struct iio_dev *indio_dev;
	u8 whoami;
	int ret;

	indio_dev = devm_iio_device_alloc(&client->dev, sizeof(*gyro));
	if (!indio_dev)
		return -ENOMEM;

	gyro = iio_priv(indio_dev);
	gyro->client = client;
	mutex_init(&gyro->lock);
	i2c_set_clientdata(client, indio_dev);

	ret = ctr_gyro_detect(client->adapter, client->addr,
			      client->flags, &whoami);
	if (ret) {
		if (ret == -ENODEV)
			dev_info(&client->dev,
				 "0x%02x answered WHO_AM_I 0x%02x, not an ITG-1010\n",
				 client->addr, whoami);
		else
			dev_dbg(&client->dev,
				"nothing at 0x%02x on bus %d (%d)\n",
				client->addr, client->adapter->nr, ret);
		return ctr_gyro_try_alt_addr(client);
	}

	ret = ctr_gyro_configure(gyro);
	if (ret) {
		dev_err(&client->dev,
			"ITG-1010 at 0x%02x did not accept its configuration (%d)\n",
			client->addr, ret);
		return ret;
	}

	/* The HAL turns the sensor on when an app requests it. */
	ret = ctr_gyro_set_power(gyro, false);
	if (ret)
		return ret;

	indio_dev->name = "itg1010";
	indio_dev->info = &ctr_gyro_info;
	indio_dev->modes = INDIO_DIRECT_MODE;
	indio_dev->channels = ctr_gyro_channels;
	indio_dev->num_channels = ARRAY_SIZE(ctr_gyro_channels);

	ret = devm_iio_device_register(&client->dev, indio_dev);
	if (ret)
		return ret;

	dev_info(&client->dev,
		 "ITG-1010 ready on bus %d addr 0x%02x (+/-2000 dps, 100 Hz)\n",
		 client->adapter->nr, client->addr);
	return 0;
}

static int ctr_gyro_remove(struct i2c_client *client)
{
	struct iio_dev *indio_dev = i2c_get_clientdata(client);
	struct ctr_gyro *gyro = iio_priv(indio_dev);

	mutex_lock(&gyro->lock);
	ctr_gyro_set_power(gyro, false);
	mutex_unlock(&gyro->lock);
	return 0;
}

#ifdef CONFIG_PM_SLEEP
static int ctr_gyro_suspend(struct device *dev)
{
	struct iio_dev *indio_dev = dev_get_drvdata(dev);
	struct ctr_gyro *gyro = iio_priv(indio_dev);
	int ret = 0;

	mutex_lock(&gyro->lock);
	gyro->resume_enabled = gyro->enabled;
	if (gyro->enabled)
		ret = ctr_gyro_set_power(gyro, false);
	mutex_unlock(&gyro->lock);
	return ret;
}

static int ctr_gyro_resume(struct device *dev)
{
	struct iio_dev *indio_dev = dev_get_drvdata(dev);
	struct ctr_gyro *gyro = iio_priv(indio_dev);
	int ret = 0;

	mutex_lock(&gyro->lock);
	if (gyro->resume_enabled)
		ret = ctr_gyro_set_power(gyro, true);
	mutex_unlock(&gyro->lock);
	return ret;
}
#endif

static SIMPLE_DEV_PM_OPS(ctr_gyro_pm_ops, ctr_gyro_suspend, ctr_gyro_resume);

static const struct i2c_device_id ctr_gyro_id[] = {
	{ "3ds-gyro", 0 },
	{ "itg1010", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, ctr_gyro_id);

static const struct of_device_id ctr_gyro_of_match[] = {
	{ .compatible = "nintendo," DRIVER_NAME },
	{ .compatible = "invensense,itg1010" },
	{ }
};
MODULE_DEVICE_TABLE(of, ctr_gyro_of_match);

static struct i2c_driver ctr_gyro_driver = {
	.driver = {
		.name = DRIVER_NAME,
		.pm = &ctr_gyro_pm_ops,
		.of_match_table = of_match_ptr(ctr_gyro_of_match),
	},
	.probe = ctr_gyro_probe,
	.remove = ctr_gyro_remove,
	.id_table = ctr_gyro_id,
};
module_i2c_driver(ctr_gyro_driver);

MODULE_DESCRIPTION("Nintendo New 3DS ITG-1010 gyroscope (I2C 2:0xD2/0xD0)");
MODULE_AUTHOR("Android 3DS port");
MODULE_LICENSE("GPL");
