// SPDX-License-Identifier: GPL-2.0-only
#include <stdarg.h>
#include <stdio.h>

#include "kernel-boundary.h"
#include "marlin2-radio.h"
#include "marlin2-bluetooth.h"
#include "marlin2-fm.h"
#include "marlin2-transport.h"
#include "marlin2-wlan.h"

/* Board owner and shared transport are linked unchanged. These fakes replace
 * platform discovery, regulator/clock/GPIO hardware, SDIO and radio interfaces.
 * The SDIO boot succeeds regardless of PA state; no RF behavior is modeled.
 */
struct marlin2_bluetooth {
	struct marlin2_channel *channel;
};
struct marlin2_fm {
	bool registered;
};
struct marlin2_wlan {
	struct marlin2_channel *channel;
};
struct cleanup_action {
	void (*function)(void *);
	void *context;
};
struct gpio_event {
	const struct gpio_desc *gpio;
	int value;
	bool direction_output;
	unsigned long time_ms;
};
static struct {
	struct platform_device pdev;
	struct platform_driver *driver;
	struct device_node node;
	struct device mmc_parent;
	struct mmc_host host;
	struct mmc_card card;
	struct sdio_func func;
	struct regmap aon, pins;
	struct gpio_desc enable, reset, request;
	struct gpio_event gpio_events[32];
	size_t gpio_event_count;
	struct regulator wcn, pa;
	struct clk clock;
	struct marlin2_transport *transport;
	struct marlin2_bluetooth bluetooth;
	struct marlin2_fm fm;
	struct marlin2_wlan wlan;
	struct cleanup_action actions[8];
	size_t action_count;
	const struct attribute_group *group;
	struct delayed_work *cleanup_work;
	unsigned long cleanup_delay;
	void *allocation;
	bool populated;
	bool irq_active;
	bool itel;
	int boot_error;
	int pa_error;
	int reset_error;
	int wlan_error;
} fixture;

unsigned long jiffies;
u32 bq_radio_session_features = 15;
static struct workqueue_struct queue;
struct workqueue_struct *system_percpu_wq = &queue;
struct sdio_driver marlin2_sdio_driver;

void *devm_kzalloc(struct device *dev, size_t bytes, int flags)
{
	assert(!fixture.allocation);
	fixture.allocation = calloc(1, bytes);
	return fixture.allocation;
}

int devm_add_action_or_reset(struct device *dev, void (*action)(void *),
			     void *context)
{
	assert(fixture.action_count < ARRAY_SIZE(fixture.actions));
	fixture.actions[fixture.action_count++] =
		(struct cleanup_action){ action, context };
	return 0;
}

void devm_remove_action(struct device *dev, void (*action)(void *),
			void *context)
{
	size_t index;

	for (index = 0; index < fixture.action_count; index++)
		if (fixture.actions[index].function == action &&
		    fixture.actions[index].context == context) {
			memmove(&fixture.actions[index],
				&fixture.actions[index + 1],
				(fixture.action_count - index - 1) *
					sizeof(fixture.actions[0]));
			fixture.action_count--;
			return;
		}
	assert(false);
}

void devm_release_action(struct device *dev, void (*action)(void *),
			 void *context)
{
	devm_remove_action(dev, action, context);
	action(context);
}

int platform_driver_register(struct platform_driver *driver)
{
	const struct of_device_id *match;

	assert(!strcmp(driver->driver.name, "bq2830l-radio"));
	fixture.driver = driver;
	fixture.pdev.dev.driver = &driver->driver;
	for (match = driver->driver.of_match_table; match->compatible; match++)
		if (of_device_is_compatible(fixture.pdev.dev.of_node,
					    match->compatible))
			return driver->probe(&fixture.pdev);
	return -ENODEV;
}

void platform_driver_unregister(struct platform_driver *driver)
{
	while (fixture.action_count) {
		struct cleanup_action action =
			fixture.actions[--fixture.action_count];
		action.function(action.context);
	}
	free(fixture.allocation);
	fixture.allocation = NULL;
	fixture.pdev.dev.driver = NULL;
}

int sdio_register_driver(struct sdio_driver *driver)
{
	return 0;
}
void sdio_unregister_driver(struct sdio_driver *driver)
{
}

struct regmap *syscon_regmap_lookup_by_phandle(struct device_node *node,
					       const char *name)
{
	if (!strcmp(name, "sprd,aon-apb"))
		return &fixture.aon;
	if (!strcmp(name, "fplinux,radio-pins"))
		return &fixture.pins;
	return ERR_PTR(-ENOENT);
}

int regmap_read(struct regmap *map, unsigned int offset, unsigned int *value)
{
	assert(offset / 4 < ARRAY_SIZE(map->words));
	*value = map->words[offset / 4];
	return 0;
}

int regmap_write(struct regmap *map, unsigned int offset, unsigned int value)
{
	if (map == &fixture.aon && offset == 0x1004)
		map->words[1] |= value;
	else if (map == &fixture.aon && offset == 0x2004)
		map->words[1] &= ~value;
	else {
		assert(offset / 4 < ARRAY_SIZE(map->words));
		map->words[offset / 4] = value;
	}
	return 0;
}

struct gpio_desc *devm_gpiod_get(struct device *dev, const char *name,
				 int flags)
{
	if (!strcmp(name, "enable"))
		return &fixture.enable;
	if (!strcmp(name, "reset"))
		return &fixture.reset;
	return &fixture.request;
}

static void record_gpio_event(struct gpio_desc *gpio, int value,
			      bool direction_output)
{
	assert(fixture.gpio_event_count < ARRAY_SIZE(fixture.gpio_events));
	fixture.gpio_events[fixture.gpio_event_count++] =
		(struct gpio_event){ gpio, value, direction_output, jiffies };
}

int gpiod_direction_output(struct gpio_desc *gpio, int value)
{
	record_gpio_event(gpio, value, true);
	if (gpio == &fixture.reset && fixture.reset_error)
		return fixture.reset_error;
	return gpiod_direction_output_raw(gpio, value);
}

void gpiod_set_value_cansleep(struct gpio_desc *gpio, int value)
{
	record_gpio_event(gpio, value, false);
	gpio->value = value;
}

struct regulator *devm_regulator_get_exclusive(struct device *dev,
					       const char *name)
{
	struct regulator *rail;

	if (!strcmp(name, "wcn"))
		rail = &fixture.wcn;
	else if (!strcmp(name, "wifipa"))
		rail = &fixture.pa;
	else
		return ERR_PTR(-ENODEV);
	assert(!rail->exclusive);
	rail->exclusive = true;
	return rail;
}

int regulator_get_voltage(struct regulator *rail)
{
	return rail->voltage_uv;
}

int regulator_set_voltage(struct regulator *rail, int minimum, int maximum)
{
	assert(rail == &fixture.wcn && minimum == maximum);
	rail->voltage_uv = minimum;
	return 0;
}

int regulator_enable(struct regulator *rail)
{
	assert(rail->exclusive);
	if (rail == &fixture.pa) {
		assert(!!fixture.wcn.enables != fixture.itel);
		assert(!!(fixture.aon.words[1] & BIT(2)) != fixture.itel);
	} else {
		if (fixture.itel)
			assert(fixture.pa.enables);
		assert(fixture.aon.words[1] & BIT(2));
		assert(fixture.wcn.voltage_uv == 1587500);
	}
	if (rail == &fixture.pa && fixture.pa_error)
		return fixture.pa_error;
	rail->enables++;
	return 0;
}

int regulator_disable(struct regulator *rail)
{
	assert(rail->enables);
	rail->enables--;
	return 0;
}

int devm_clk_hw_register(struct device *dev, struct clk_hw *hw)
{
	return 0;
}

struct clk *devm_clk_hw_get_clk(struct device *dev, struct clk_hw *hw,
				const char *name)
{
	fixture.clock.hw = hw;
	return &fixture.clock;
}

int clk_prepare_enable(struct clk *clock)
{
	return clock->hw->init->ops->prepare(clock->hw);
}

void clk_disable_unprepare(struct clk *clock)
{
	clock->hw->init->ops->unprepare(clock->hw);
}

int of_platform_populate(struct device_node *node, const void *matches,
			 const void *lookup, struct device *parent)
{
	struct marlin2_boot_result result = {
		.phase = MARLIN2_BOOT_COMPLETE,
		.ready = true,
	};
	const struct marlin2_radio_boot_config *config;

	config = marlin2_radio_get_boot_config(&fixture.func);
	assert(config && config->require_get_info == fixture.itel);
	if (fixture.itel) {
		result.chip_id[0] = 0x23490001;
		result.chip_id[1] = result.chip_id[0];
		result.image_bytes = 592896;
		result.image_verified = true;
		result.calibration_verified = true;
	}
	fixture.populated = true;
	marlin2_radio_report(&fixture.func, fixture.boot_error, &result);
	return 0;
}

void of_platform_depopulate(struct device *dev)
{
	fixture.populated = false;
}
bool of_device_is_compatible(struct device_node *node, const char *name)
{
	return node && !strcmp(name, node->compatible);
}

bool mod_delayed_work(struct workqueue_struct *workqueue,
		      struct delayed_work *work, unsigned long delay)
{
	work->pending = true;
	fixture.cleanup_work = work;
	fixture.cleanup_delay = delay;
	return true;
}
int device_add_group(struct device *dev, const struct attribute_group *group)
{
	fixture.group = group;
	return 0;
}
void device_remove_group(struct device *dev,
			 const struct attribute_group *group)
{
	assert(fixture.group == group);
	fixture.group = NULL;
}
int device_property_read_string(struct device *dev, const char *name,
				const char **value)
{
	if (strcmp(name, "bluetooth-config-name"))
		return -ENOENT;
	if (fixture.itel)
		*value = "ums9117/itel-neo-r60-plus-wcn-bluetooth.bin";
	else
		*value = "ums9117/bq-2830l-tank-connect-max-wcn-bluetooth.bin";
	return 0;
}
int device_property_read_u32(struct device *dev, const char *name, u32 *value)
{
	if (!strcmp(name, "fplinux,radio-pad-0464"))
		*value = fixture.itel ? 0x2001 : 0x102001;
	else if (!strcmp(name, "fplinux,boot-timeout-ms"))
		*value = fixture.itel ? 120000 : 60000;
	else
		return -ENOENT;
	return 0;
}

bool device_property_read_bool(struct device *dev, const char *name)
{
	if (!strcmp(name, "fplinux,fm"))
		return !fixture.itel;
	if (!strcmp(name, "fplinux,wifipa-first") ||
	    !strcmp(name, "fplinux,reset-after-enable") ||
	    !strcmp(name, "fplinux,require-get-info"))
		return fixture.itel;
	assert(false);
}

int request_firmware_direct(const struct firmware **firmware, const char *name,
			    struct device *dev)
{
	static const u8 pskey[220] = { [0] = 0x42, [219] = 0xa5 };
	static const struct firmware bluetooth = {
		.data = pskey,
		.size = sizeof(pskey),
	};

	if (strcmp(name, "ums9117/itel-neo-r60-plus-wcn-bluetooth.bin") &&
	    strcmp(name, "ums9117/bq-2830l-tank-connect-max-wcn-bluetooth.bin"))
		return -ENOENT;
	*firmware = &bluetooth;
	return 0;
}
void release_firmware(const struct firmware *firmware)
{
}
ssize_t sysfs_emit(char *buffer, const char *format, ...)
{
	ssize_t length;
	va_list args;

	va_start(args, format);
	length = vsnprintf(buffer, 4096, format, args);
	va_end(args);
	return length;
}
ssize_t sysfs_emit_at(char *buffer, ssize_t offset, const char *format, ...)
{
	ssize_t length;
	va_list args;

	assert(offset >= 0 && offset < 4096);
	va_start(args, format);
	length = vsnprintf(buffer + offset, 4096 - offset, format, args);
	va_end(args);
	return length;
}
int dev_err_probe(struct device *dev, int error, const char *format, ...)
{
	return error;
}
void bq_radio_host_log(const void *dev, const char *format, ...)
{
}

int request_threaded_irq(int irq, void *primary,
			 irqreturn_t (*thread)(int, void *),
			 unsigned long flags, const char *name, void *context)
{
	assert(!fixture.irq_active);
	fixture.irq_active = true;
	return 0;
}
void free_irq(int irq, void *context)
{
	fixture.irq_active = false;
}
void disable_irq_nosync(int irq)
{
}
void sdio_claim_host(struct sdio_func *func)
{
}
void sdio_release_host(struct sdio_func *func)
{
}
int sdio_readsb(struct sdio_func *func, void *buffer, unsigned int address,
		size_t bytes)
{
	return -ENODATA;
}

int sdio_writesb(struct sdio_func *func, unsigned int address,
		 const void *buffer, size_t bytes)
{
	return 0;
}

int marlin2_sdio_bt_write_locked(struct sdio_func *func, const u8 *data,
				 size_t bytes)
{
	return sdio_writesb(func, 0, data, bytes);
}

static void receive_unused(void *context, u8 subtype, const u8 *data,
			   size_t bytes)
{
}
static const struct marlin2_channel_ops channel_ops = {
	.receive = receive_unused
};

struct marlin2_bluetooth *
marlin2_bluetooth_register(struct device *dev,
			   struct marlin2_transport *transport,
			   const u8 pskey[MARLIN2_BLUETOOTH_PSKEY_BYTES])
{
	assert(pskey[0] == 0x42 && pskey[219] == 0xa5);
	fixture.bluetooth.channel = marlin2_channel_register(
		transport, MARLIN2_CLIENT_BLUETOOTH, &channel_ops, NULL);
	assert(!IS_ERR(fixture.bluetooth.channel));
	return &fixture.bluetooth;
}

int marlin2_bluetooth_wait_ready(struct marlin2_bluetooth *bt)
{
	return marlin2_channel_open(bt->channel);
}

void marlin2_bluetooth_unregister(struct marlin2_bluetooth *bt)
{
	marlin2_channel_unregister(bt->channel);
	bt->channel = NULL;
}

struct marlin2_fm *marlin2_fm_register(struct device *dev,
				       struct marlin2_transport *transport)
{
	fixture.fm.registered = true;
	return &fixture.fm;
}

void marlin2_fm_unregister(struct marlin2_fm *fm)
{
	fm->registered = false;
}

struct marlin2_wlan *
marlin2_wlan_register(struct device *dev,
		      const struct marlin2_wlan_radio_ops *ops, void *context,
		      struct marlin2_transport *transport)
{
	fixture.transport = transport;
	fixture.wlan.channel = marlin2_channel_register(
		transport, MARLIN2_CLIENT_WLAN, &channel_ops, NULL);
	assert(!IS_ERR(fixture.wlan.channel));
	return &fixture.wlan;
}

int marlin2_wlan_start(struct marlin2_wlan *wlan)
{
	assert(fixture.populated && fixture.irq_active);
	if (fixture.wlan_error)
		return fixture.wlan_error;
	return marlin2_channel_open(wlan->channel);
}

void marlin2_wlan_unregister(struct marlin2_wlan *wlan)
{
	marlin2_channel_unregister(wlan->channel);
}

static void prepare_fixture(bool inherited_on, bool itel)
{
	memset(&fixture, 0, sizeof(fixture));
	jiffies = 0;
	fixture.pdev.dev.of_node = &fixture.node;
	fixture.node.compatible = "fplinux,ums9117-marlin2-radio";
	fixture.itel = itel;
	fixture.mmc_parent.parent = &fixture.pdev.dev;
	fixture.host =
		(struct mmc_host){ 10240, 10240, 20, &fixture.mmc_parent };
	fixture.card.host = &fixture.host;
	fixture.card.cccr.multi_block = true;
	fixture.func.card = &fixture.card;
	fixture.func.num = 1;
	fixture.func.cur_blksize = 512;
	fixture.request.irq = 13;
	fixture.wcn.voltage_uv = 1800000;
	/* An exclusive regulator handle begins with the inherited enable count. */
	fixture.pa.enables = inherited_on ? 1 : 0;
}

static void setup(bool inherited_on, bool itel)
{
	prepare_fixture(inherited_on, itel);
	assert(!bq_radio_host_init());
}

static void check_fm_feature_admission(void)
{
	static const struct {
		u32 features;
		bool fm;
		bool wifi;
	} cases[] = {
		{ 2, false, false }, { 3, false, false }, { 6, false, false },
		{ 7, true, false },  { 10, false, true }, { 15, true, true },
	};
	size_t i;

	for (i = 0; i < ARRAY_SIZE(cases); ++i) {
		bq_radio_session_features = cases[i].features;
		setup(false, false);
		assert(fixture.fm.registered == cases[i].fm);
		assert(!!fixture.wlan.channel == cases[i].wifi);
		bq_radio_host_exit();
	}
	bq_radio_session_features = 15;
}

static void check_gpio_events(const struct gpio_event *expected, size_t count,
			      unsigned long elapsed_ms)
{
	size_t index;

	assert(fixture.gpio_event_count == count && jiffies == elapsed_ms);
	for (index = 0; index < count; index++) {
		const struct gpio_event *event = &fixture.gpio_events[index];

		assert(event->gpio == expected[index].gpio);
		assert(event->value == expected[index].value);
		assert(event->direction_output ==
		       expected[index].direction_output);
		assert(event->time_ms == expected[index].time_ms);
	}
}

static void check_restored(bool inherited_on)
{
	assert(fixture.pa.enables == (inherited_on ? 1U : 0U));
	assert(!fixture.wcn.enables && fixture.wcn.voltage_uv == 1800000);
	assert(!fixture.populated && !fixture.irq_active);
}

static void check_shared_lifetime(bool inherited_on)
{
	struct marlin2_channel *other;

	setup(inherited_on, false);
	assert(fixture.fm.registered);
	assert(!marlin2_channel_open(fixture.wlan.channel));
	printf("active supplies: inherited_on=%u pa_enabled=%u wcn_enabled=%u\n",
	       inherited_on, fixture.pa.enables != 0, fixture.wcn.enables != 0);
	fflush(stdout);
	assert(fixture.pa.enables && fixture.wcn.enables);
	other = marlin2_channel_register(fixture.transport,
					 MARLIN2_CLIENT_BLUETOOTH, &channel_ops,
					 NULL);
	assert(!IS_ERR(other) && !marlin2_channel_open(other));
	marlin2_channel_close(fixture.wlan.channel);
	assert(fixture.pa.enables && fixture.wcn.enables);
	assert(fixture.populated && fixture.irq_active);
	marlin2_channel_close(other);
	check_restored(inherited_on);
	marlin2_channel_unregister(other);
	bq_radio_host_exit();
}

static void check_failed_boot(bool pa_failure)
{
	setup(false, false);
	if (pa_failure)
		fixture.pa_error = -EIO;
	else
		fixture.boot_error = -EIO;
	assert(marlin2_channel_open(fixture.wlan.channel) == -EIO);
	check_restored(false);
	fixture.pa_error = 0;
	fixture.boot_error = 0;
	assert(!marlin2_channel_open(fixture.wlan.channel));
	marlin2_channel_close(fixture.wlan.channel);
	check_restored(false);
	bq_radio_host_exit();
}

static struct device_attribute *radio_attribute(const char *name)
{
	struct attribute **attribute;

	for (attribute = fixture.group->attrs; *attribute; attribute++)
		if (!strcmp((*attribute)->name, name))
			return container_of(*attribute, struct device_attribute,
					    attr);
	return NULL;
}

static void check_wlan_start(void)
{
	struct device_attribute *start;

	setup(false, false);
	start = radio_attribute("wlan_start");
	assert(start && start->store);
	assert(start->store(&fixture.pdev.dev, start, "0", 1) == -EINVAL);
	check_restored(false);

	fixture.boot_error = -ETIMEDOUT;
	assert(start->store(&fixture.pdev.dev, start, "1", 1) == -ETIMEDOUT);
	check_restored(false);
	fixture.boot_error = 0;

	fixture.wlan_error = -EIO;
	assert(start->store(&fixture.pdev.dev, start, "1", 1) == -EIO);
	check_restored(false);
	fixture.wlan_error = 0;

	assert(start->store(&fixture.pdev.dev, start, "1", 1) == 1);
	assert(fixture.populated && fixture.irq_active);
	assert(fixture.wcn.enables && fixture.pa.enables);
	marlin2_channel_close(fixture.wlan.channel);
	check_restored(false);
	bq_radio_host_exit();
}

static void check_bq_shutdown(void)
{
	const struct gpio_event expected[] = {
		{ &fixture.reset, 1, true, 0 },
		{ &fixture.enable, 0, true, 0 },
		{ &fixture.enable, 1, false, 100 },
		{ &fixture.reset, 1, false, 102 },
		{ &fixture.reset, 0, false, 104 },
	};
	struct device_attribute *start;

	setup(false, false);
	fixture.pins.words[0x464 / 4] = 0x2001;
	start = radio_attribute("start");
	assert(start && start->store);
	assert(!marlin2_channel_open(fixture.wlan.channel));
	assert(start->store(&fixture.pdev.dev, start, "1", 1) == 1);
	assert(fixture.populated && fixture.irq_active &&
	       fixture.fm.registered);
	assert(fixture.pins.words[0x464 / 4] == 0x102001);
	check_gpio_events(expected, ARRAY_SIZE(expected), 106);
	assert(marlin2_radio_deadline(&fixture.func) == 60000);

	fixture.driver->shutdown(&fixture.pdev);
	check_restored(false);
	assert(!fixture.bluetooth.channel && !fixture.fm.registered);
	assert(!fixture.group && !(fixture.aon.words[1] & BIT(2)));
	assert(fixture.pins.words[0x464 / 4] == 0x2001);
	bq_radio_host_exit();
}

static void check_itel_runtime(void)
{
	const struct gpio_event expected[] = {
		{ &fixture.enable, 0, true, 0 },
		{ &fixture.enable, 1, false, 100 },
		{ &fixture.reset, 1, true, 100 },
		{ &fixture.reset, 0, false, 102 },
	};
	struct device_attribute *start;

	setup(false, true);
	assert(fixture.wlan.channel && !fixture.fm.registered);
	assert(!fixture.populated && !fixture.cleanup_work);
	start = radio_attribute("start");
	assert(start && start->store);
	fixture.pins.words[0x464 / 4] = 0x102001;

	assert(!marlin2_channel_open(fixture.wlan.channel));
	assert(fixture.populated && fixture.wcn.enables && fixture.pa.enables);
	assert(fixture.pins.words[0x464 / 4] == 0x2001);
	assert(fixture.irq_active && !fixture.cleanup_work);
	check_gpio_events(expected, ARRAY_SIZE(expected), 124);
	assert(marlin2_radio_deadline(&fixture.func) == 120000);
	assert(start->store(&fixture.pdev.dev, start, "1", 1) == 1);
	marlin2_channel_close(fixture.wlan.channel);
	assert(fixture.populated && fixture.irq_active);
	assert(fixture.wcn.enables && fixture.pa.enables);

	bq_radio_host_exit();
	check_restored(false);
	assert(!fixture.bluetooth.channel);
	assert(fixture.pins.words[0x464 / 4] == 0x102001);
	assert(!(fixture.aon.words[1] & BIT(2)));
}

static void check_itel_diagnostic(void)
{
	struct device_attribute *result;
	struct device_attribute *boot;
	char text[4096];

	setup(false, true);
	result = radio_attribute("result");
	boot = radio_attribute("boot");
	assert(result && result->show && boot && boot->store);
	assert(boot->store(&fixture.pdev.dev, boot, "1", 1) == 1);
	assert(fixture.populated && fixture.cleanup_work &&
	       !fixture.cleanup_delay);
	fixture.cleanup_work->work.function(&fixture.cleanup_work->work);
	check_restored(false);
	assert(result->show(&fixture.pdev.dev, result, text) > 0);
	assert(strstr(text, "error=0 cleanup_error=0 restored=1"));
	assert(strstr(text, "chip_id0=0x23490001 chip_id1=0x23490001"));
	assert(strstr(text, "phase=complete image_bytes=592896"));
	assert(strstr(text, "image_verified=1 calibration_verified=1"));
	bq_radio_host_exit();
}

static void check_itel_reset_failure_turns_enable_back_off(void)
{
	const struct gpio_event expected[] = {
		{ &fixture.enable, 0, true, 0 },
		{ &fixture.enable, 1, false, 100 },
		{ &fixture.reset, 1, true, 100 },
		{ &fixture.enable, 0, false, 100 },
	};

	setup(false, true);
	fixture.reset_error = -EIO;
	fixture.pins.words[0x464 / 4] = 0x102001;
	assert(marlin2_channel_open(fixture.wlan.channel) == -EIO);
	check_gpio_events(expected, ARRAY_SIZE(expected), 100);
	check_restored(false);
	assert(fixture.pins.words[0x464 / 4] == 0x102001);
	assert(!(fixture.aon.words[1] & BIT(2)));
	bq_radio_host_exit();
}

int main(void)
{
	check_fm_feature_admission();
	check_shared_lifetime(false);
	check_shared_lifetime(true);
	check_failed_boot(false);
	check_failed_boot(true);
	check_wlan_start();
	check_bq_shutdown();
	check_itel_runtime();
	check_itel_diagnostic();
	check_itel_reset_failure_turns_enable_back_off();
	puts("Marlin2 radio power host component cases passed");
	return 0;
}
