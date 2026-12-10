/* SPDX-License-Identifier: GPL-2.0-only */
/* Oppo A37 LM3642 flash on Qualcomm CCI. */
#include <linux/delay.h>
#include <linux/gpio.h>
#include <linux/kref.h>
#include <linux/leds.h>
#include <linux/module.h>
#include <linux/of_gpio.h>
#include <linux/pinctrl/consumer.h>
#include <linux/proc_fs.h>
#include <linux/regulator/consumer.h>
#include "msm_flash.h"
#include "msm_cci.h"

#define LM3642_FEATURES		0x08
#define LM3642_CURRENT		0x09
#define LM3642_ENABLE		0x0a
#define LM3642_FLAGS		0x0b
#define LM3642_TORCH_PIN		BIT(4)
#define LM3642_STROBE_MODE	(BIT(5) | 3)
#define LM3642_FAULT		(BIT(4) | BIT(2) | BIT(1))
#define LM3642_FLASH_STEP_UA	93750
#define A37_FLASH_LIMIT_MS	500

struct a37_flash {
	struct device *dev;
	struct msm_sd_subdev subdev;
	struct v4l2_file_operations fops;
	void (*release_video)(struct video_device *);
	struct kref refs;
	struct msm_camera_i2c_client bus;
	struct msm_camera_cci_client cci;
	struct regulator *vio;
	struct pinctrl *pins;
	struct pinctrl_state *active, *sleep;
	struct led_classdev torch;
	struct work_struct torch_work;
	struct delayed_work flash_off;
	struct proc_dir_entry *proc;
	struct mutex lock;
	unsigned long flash_deadline;
	int torch_pin, strobe_pin, torch_request, proc_mode;
	u32 id, max_flash_steps;
	bool rail_on, standalone, camera_open, strobe_on, stopping;
};

static int a37_flash_write(struct a37_flash *f, u8 reg, u8 value)
{
	return msm_camera_cci_i2c_write(&f->bus, reg, value,
				       MSM_CAMERA_I2C_BYTE_DATA);
}

static void a37_flash_pins_off(struct a37_flash *f)
{
	gpio_set_value_cansleep(f->torch_pin, 0);
	gpio_set_value_cansleep(f->strobe_pin, 0);
}

static int a37_flash_power_off(struct a37_flash *f)
{
	int rc, pin_rc;

	pin_rc = pinctrl_select_state(f->pins, f->sleep);
	f->standalone = false;
	cancel_delayed_work(&f->flash_off);
	if (!f->rail_on)
		return pin_rc;
	rc = regulator_disable(f->vio);
	if (rc)
		return rc;
	f->rail_on = false;
	rc = regulator_set_voltage(f->vio, 0, 1800000);
	return rc ? rc : pin_rc;
}

static int a37_flash_power_on(struct a37_flash *f)
{
	int rc;

	if (!f->rail_on) {
		rc = regulator_set_voltage(f->vio, 1800000, 1800000);
		if (rc)
			return rc;
		rc = regulator_enable(f->vio);
		if (rc) {
			regulator_set_voltage(f->vio, 0, 1800000);
			return rc;
		}
		f->rail_on = true;
		usleep_range(5000, 6000);
	}
	return pinctrl_select_state(f->pins, f->active);
}

/* Lock held. The GPIOs can stop torch even if a CCI transfer fails. */
static int a37_flash_set(struct a37_flash *f, int mode, int ma, int ms,
			 bool standalone)
{
	u8 enable = 0, current_reg = 0, features = 0;
	int rc, end_rc, steps;
	u16 flags;

	f->strobe_on = false;
	a37_flash_pins_off(f);
	if (mode == MSM_CAMERA_LED_OFF) {
		if (!f->rail_on)
			return 0;
	} else {
		rc = a37_flash_power_on(f);
		if (rc)
			goto power_off;
	}
	rc = msm_sensor_cci_i2c_util(&f->bus, MSM_CCI_INIT);
	if (rc)
		goto power_off;
	if (mode == MSM_CAMERA_LED_OFF) {
		rc = a37_flash_write(f, LM3642_ENABLE, 0);
		goto release_bus;
	}

	rc = msm_camera_cci_i2c_read(&f->bus, LM3642_FLAGS, &flags,
				     MSM_CAMERA_I2C_BYTE_DATA);
	if (rc)
		goto release_bus;
	if (flags & LM3642_FAULT) {
		rc = -EIO;
		goto release_bus;
	}
	if (mode == MSM_CAMERA_LED_HIGH) {
		steps = f->max_flash_steps;
		if (ma > 0)
			steps = min(steps, min(ma, 1500) * 1000 /
				    LM3642_FLASH_STEP_UA);
		if (!steps) {
			rc = -ERANGE;
			goto release_bus;
		}
		current_reg = steps - 1;
		ms = ms > 0 ? min(ms, A37_FLASH_LIMIT_MS) : A37_FLASH_LIMIT_MS;
		features = DIV_ROUND_UP(ms, 100) - 1;
		enable = LM3642_STROBE_MODE;
		rc = a37_flash_write(f, LM3642_FEATURES, features);
	} else {
		/* 48 mA for the flashlight. Allow 94 mA for camera preflash. */
		if (!standalone && (ma <= 0 || ma >= 94))
			current_reg = BIT(4);
		enable = LM3642_TORCH_PIN;
	}
	if (!rc)
		rc = a37_flash_write(f, LM3642_CURRENT, current_reg);
	if (!rc)
		rc = a37_flash_write(f, LM3642_ENABLE, enable);
	if (!rc)
		gpio_set_value_cansleep(mode == MSM_CAMERA_LED_HIGH ?
					f->strobe_pin : f->torch_pin, 1);

release_bus:
	end_rc = msm_sensor_cci_i2c_util(&f->bus, MSM_CCI_RELEASE);
	if (!rc)
		rc = end_rc;
	if (!rc && mode != MSM_CAMERA_LED_OFF) {
		f->standalone = standalone;
		if (mode == MSM_CAMERA_LED_HIGH) {
			unsigned long delay = msecs_to_jiffies(ms);

			f->strobe_on = true;
			f->flash_deadline = jiffies + delay;
			mod_delayed_work(system_wq, &f->flash_off, delay);
		} else {
			cancel_delayed_work(&f->flash_off);
		}
		return 0;
	}
power_off:
	a37_flash_pins_off(f);
	end_rc = a37_flash_power_off(f);
	return rc ? rc : end_rc;
}

static void a37_flash_end(struct work_struct *work)
{
	struct a37_flash *f = container_of(to_delayed_work(work),
					    struct a37_flash, flash_off);

	mutex_lock(&f->lock);
	if (!f->stopping && f->strobe_on &&
	    time_after_eq(jiffies, f->flash_deadline))
		a37_flash_set(f, MSM_CAMERA_LED_OFF, 0, 0, false);
	mutex_unlock(&f->lock);
}

static int a37_torch(struct a37_flash *f, bool on)
{
	int rc;

	if (f->stopping)
		return -ENODEV;
	if (on && (f->camera_open || f->proc_mode == 5))
		return -EBUSY;
	if (on == f->standalone)
		return 0;
	rc = a37_flash_set(f, on ? MSM_CAMERA_LED_LOW : MSM_CAMERA_LED_OFF,
			   0, 0, on);
	f->proc_mode = f->standalone;
	return rc;
}

static void a37_torch_work(struct work_struct *work)
{
	struct a37_flash *f = container_of(work, struct a37_flash, torch_work);
	int rc;

	mutex_lock(&f->lock);
	rc = a37_torch(f, READ_ONCE(f->torch_request));
	mutex_unlock(&f->lock);
	if (rc && rc != -EBUSY && rc != -ENODEV)
		dev_err_ratelimited(f->dev, "torch request failed: %d\n", rc);
}

static void a37_torch_set(struct led_classdev *led, enum led_brightness value)
{
	struct a37_flash *f = container_of(led, struct a37_flash, torch);

	WRITE_ONCE(f->torch_request, value);
	schedule_work(&f->torch_work);
}

static ssize_t a37_flash_proc_read(struct file *file, char __user *buf,
				  size_t count, loff_t *pos)
{
	struct a37_flash *f = PDE_DATA(file_inode(file));
	char value = '0' + READ_ONCE(f->proc_mode);

	return simple_read_from_buffer(buf, count, pos, &value, 1);
}

static ssize_t a37_flash_proc_write(struct file *file, const char __user *buf,
				   size_t count, loff_t *pos)
{
	struct a37_flash *f = PDE_DATA(file_inode(file));
	unsigned int mode;
	int rc;

	rc = kstrtouint_from_user(buf, count, 10, &mode);
	if (rc)
		return rc;
	mutex_lock(&f->lock);
	if (f->stopping) {
		rc = -ENODEV;
	} else if (mode == 0 || mode == 1) {
		rc = a37_torch(f, mode == 1);
	} else if (mode == 5 || mode == 6) {
		/* Camera HAL ownership markers. */
		if (mode == 5 && f->standalone)
			rc = a37_torch(f, false);
		if (!rc)
			f->proc_mode = mode;
	} else {
		rc = -EINVAL;
	}
	mutex_unlock(&f->lock);
	return rc ? rc : count;
}

static const struct file_operations a37_flash_proc_ops = {
	.owner = THIS_MODULE,
	.read = a37_flash_proc_read,
	.write = a37_flash_proc_write,
	.llseek = default_llseek,
};

static long a37_flash_ioctl(struct v4l2_subdev *sd, unsigned int cmd, void *arg)
{
	struct a37_flash *f = v4l2_get_subdevdata(sd);
	struct msm_camera_led_cfg_t *cfg = arg;
	int rc = 0;

	mutex_lock(&f->lock);
	if (f->stopping) {
		rc = -ENODEV;
		goto out;
	}
	switch (cmd) {
	case VIDIOC_MSM_SENSOR_GET_SUBDEV_ID:
		*(u32 *)arg = f->id;
		break;
	case VIDIOC_MSM_FLASH_LED_DATA_CFG:
		switch (cfg->cfgtype) {
		case MSM_CAMERA_LED_INIT:
			if (f->standalone)
				rc = a37_torch(f, false);
			if (rc)
				break;
			f->camera_open = true;
			memset(cfg, 0, sizeof(*cfg));
			cfg->cfgtype = MSM_CAMERA_LED_INIT;
			cfg->torch_current[0] = 94;
			cfg->flash_current[0] = DIV_ROUND_UP(
				f->max_flash_steps * LM3642_FLASH_STEP_UA, 1000);
			cfg->flash_duration[0] = A37_FLASH_LIMIT_MS;
			break;
		case MSM_CAMERA_LED_RELEASE:
			f->camera_open = false;
			/* fall through */
		case MSM_CAMERA_LED_OFF:
			if (!f->standalone)
				rc = a37_flash_set(f, MSM_CAMERA_LED_OFF, 0, 0, false);
			break;
		case MSM_CAMERA_LED_LOW:
			rc = a37_flash_set(f, MSM_CAMERA_LED_LOW,
					   cfg->torch_current[0], 0, false);
			break;
		case MSM_CAMERA_LED_HIGH:
			rc = a37_flash_set(f, MSM_CAMERA_LED_HIGH, cfg->flash_current[0],
					   cfg->flash_duration[0], false);
			break;
		default:
			rc = -EINVAL;
		}
		break;
	case MSM_SD_SHUTDOWN:
		f->camera_open = false;
		if (f->proc_mode == 5)
			f->proc_mode = 6;
		if (!f->standalone)
			rc = a37_flash_set(f, MSM_CAMERA_LED_OFF, 0, 0, false);
		break;
	case MSM_SD_NOTIFY_FREEZE:
	case MSM_SD_UNNOTIFY_FREEZE:
		break;
	default:
		rc = -ENOIOCTLCMD;
	}
out:
	mutex_unlock(&f->lock);
	return rc;
}

static const struct v4l2_subdev_core_ops a37_flash_core_ops = {
	.ioctl = a37_flash_ioctl,
};
static const struct v4l2_subdev_ops a37_flash_ops = {
	.core = &a37_flash_core_ops,
};

static void a37_flash_free(struct kref *ref)
{
	kfree(container_of(ref, struct a37_flash, refs));
}

static void a37_flash_release_video(struct video_device *vdev)
{
	struct a37_flash *f = v4l2_get_subdevdata(video_get_drvdata(vdev));

	f->release_video(vdev);
	kref_put(&f->refs, a37_flash_free);
}

static int a37_flash_gpio(struct device *dev, const char *prop, const char *name)
{
	u32 index;
	int gpio, rc;

	rc = of_property_read_u32(dev->of_node, prop, &index);
	if (rc)
		return rc;
	gpio = of_get_gpio(dev->of_node, index);
	if (gpio < 0)
		return gpio;
	rc = devm_gpio_request_one(dev, gpio, GPIOF_OUT_INIT_LOW, name);
	return rc ? rc : gpio;
}

static void a37_flash_stop(struct a37_flash *f)
{
	mutex_lock(&f->lock);
	f->stopping = true;
	a37_flash_set(f, MSM_CAMERA_LED_OFF, 0, 0, false);
	mutex_unlock(&f->lock);
	cancel_work_sync(&f->torch_work);
	cancel_delayed_work_sync(&f->flash_off);
}

static int a37_flash_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np = dev->of_node;
	struct v4l2_subdev *sd;
	struct a37_flash *f;
	u32 addr, master, ma;
	int rc;

	f = kzalloc(sizeof(*f), GFP_KERNEL);
	if (!f)
		return -ENOMEM;
	kref_init(&f->refs);
	mutex_init(&f->lock);
	INIT_WORK(&f->torch_work, a37_torch_work);
	INIT_DELAYED_WORK(&f->flash_off, a37_flash_end);
	f->dev = dev;
	f->cci.cci_subdev = msm_cci_get_subdev();
	if (!f->cci.cci_subdev) {
		rc = -EPROBE_DEFER;
		goto put;
	}
	if (of_property_read_u32(np, "qcom,slave-id", &addr) ||
	    of_property_read_u32(np, "qcom,cci-master", &master) ||
	    of_property_read_u32(np, "cell-index", &f->id) ||
	    of_property_read_u32(np, "qcom,max-current", &ma) ||
	    !addr || (addr & 1) || addr > 0xfe || master >= MASTER_MAX ||
	    ma < 94 || ma > 1500) {
		rc = -EINVAL;
		goto put;
	}

	f->max_flash_steps = ma * 1000 / LM3642_FLASH_STEP_UA;
	f->cci.sid = addr >> 1;
	f->cci.retries = 3;
	f->cci.cci_i2c_master = master;
	f->cci.share_active_bus = true;
	f->bus.cci_client = &f->cci;
	f->bus.addr_type = MSM_CAMERA_I2C_BYTE_ADDR;
	f->vio = devm_regulator_get(dev, "cam_vio");
	if (IS_ERR(f->vio)) {
		rc = PTR_ERR(f->vio);
		goto put;
	}
	f->pins = devm_pinctrl_get(dev);
	if (IS_ERR(f->pins)) {
		rc = PTR_ERR(f->pins);
		goto put;
	}
	f->active = pinctrl_lookup_state(f->pins, "cam_flash_default");
	f->sleep = pinctrl_lookup_state(f->pins, "cam_flash_suspend");
	if (IS_ERR(f->active) || IS_ERR(f->sleep)) {
		rc = IS_ERR(f->active) ? PTR_ERR(f->active) : PTR_ERR(f->sleep);
		goto put;
	}
	f->torch_pin = a37_flash_gpio(dev, "qcom,gpio-flash-en", "lm3642-torch");
	if (f->torch_pin < 0) {
		rc = f->torch_pin;
		goto put;
	}
	f->strobe_pin = a37_flash_gpio(dev, "qcom,gpio-flash-now", "lm3642-strobe");
	if (f->strobe_pin < 0) {
		rc = f->strobe_pin;
		goto put;
	}
	rc = pinctrl_select_state(f->pins, f->sleep);
	if (rc)
		goto put;

	sd = &f->subdev.sd;
	v4l2_subdev_init(sd, &a37_flash_ops);
	v4l2_set_subdevdata(sd, f);
	strlcpy(sd->name, "msm_flash", sizeof(sd->name));
	sd->flags |= V4L2_SUBDEV_FL_HAS_DEVNODE;
	rc = media_entity_init(&sd->entity, 0, NULL, 0);
	if (rc)
		goto put;
	sd->entity.type = MEDIA_ENT_T_V4L2_SUBDEV;
	sd->entity.group_id = MSM_CAMERA_SUBDEV_LED_FLASH;
	f->subdev.close_seq = MSM_SD_CLOSE_2ND_CATEGORY | 1;
	rc = msm_sd_register(&f->subdev);
	if (rc)
		goto entity;
	kref_get(&f->refs);
	f->release_video = sd->devnode->release;
	sd->devnode->release = a37_flash_release_video;
	msm_cam_copy_v4l2_subdev_fops(&f->fops);
#ifdef CONFIG_COMPAT
	/* The legacy ioctls contain only 32-bit integers. */
	f->fops.compat_ioctl32 = f->fops.unlocked_ioctl;
#endif
	sd->devnode->fops = &f->fops;

	f->torch.name = "torch-light0";
	f->torch.max_brightness = 1;
	f->torch.brightness_set = a37_torch_set;
	rc = led_classdev_register(dev, &f->torch);
	if (rc)
		goto unregister;
	f->proc = proc_create_data("qcom_flash", 0664, NULL, &a37_flash_proc_ops, f);
	if (!f->proc) {
		rc = -ENOMEM;
		goto led;
	}
	proc_set_user(f->proc, GLOBAL_ROOT_UID, KGIDT_INIT(1006)); /* Android camera */
	platform_set_drvdata(pdev, f);
	return 0;

led:
	led_classdev_unregister(&f->torch);
unregister:
	a37_flash_stop(f);
	msm_sd_unregister(&f->subdev);
entity:
	media_entity_cleanup(&sd->entity);
put:
	kref_put(&f->refs, a37_flash_free);
	return rc;
}

static void a37_flash_shutdown(struct platform_device *pdev)
{
	a37_flash_stop(platform_get_drvdata(pdev));
}

static int a37_flash_remove(struct platform_device *pdev)
{
	struct a37_flash *f = platform_get_drvdata(pdev);

	proc_remove(f->proc);
	led_classdev_unregister(&f->torch);
	a37_flash_stop(f);
	msm_sd_unregister(&f->subdev);
	media_entity_cleanup(&f->subdev.sd.entity);
	kref_put(&f->refs, a37_flash_free);
	return 0;
}

static const struct of_device_id a37_flash_match[] = {
	{ .compatible = "oppo,a37-lm3642" },
	{}
};
MODULE_DEVICE_TABLE(of, a37_flash_match);

static struct platform_driver a37_flash_driver = {
	.driver = {
		.name = "a37-lm3642",
		.of_match_table = a37_flash_match,
	},
	.probe = a37_flash_probe,
	.remove = a37_flash_remove,
	.shutdown = a37_flash_shutdown,
};
module_platform_driver(a37_flash_driver);
MODULE_LICENSE("GPL v2");
