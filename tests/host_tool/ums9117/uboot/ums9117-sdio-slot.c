// SPDX-License-Identifier: GPL-2.0-only
/*
 * Characterize slot ownership and power policy with fake MMIO/ADI.
 */
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>

#include "ums9117-sdio-slot.h"

struct fake_slot {
	u32 regs[UMS9117_SDIO_SLOT_REG_COUNT];
	u32 controller[UMS9117_SDIO_REG_COUNT];
	u16 analog[UMS9117_SDIO_SLOT_ANALOG_COUNT];
	enum ums9117_sdio_slot_reg pin_writes[UMS9117_SDIO_SLOT_PIN_COUNT];
	u32 pin_values[UMS9117_SDIO_SLOT_PIN_COUNT];
	unsigned int pin_write_count;
	unsigned int writes;
	u32 sleep_ms;
	u64 time_us;
};

static int expect(bool condition, const char *message);

static u32 fake_read(void *context, enum ums9117_sdio_slot_reg reg)
{
	return ((struct fake_slot *)context)->regs[reg];
}

static void fake_write(void *context, enum ums9117_sdio_slot_reg reg, u32 value)
{
	struct fake_slot *fake = context;

	fake->regs[reg] = value;
	if (reg == UMS9117_SDIO_SLOT_REG_GATE_SET)
		fake->regs[UMS9117_SDIO_SLOT_REG_GATE_STATE] |= value;
	if (reg == UMS9117_SDIO_SLOT_REG_GATE_CLEAR)
		fake->regs[UMS9117_SDIO_SLOT_REG_GATE_STATE] &= ~value;
	if (reg == UMS9117_SDIO_SLOT_REG_RESET_SET)
		fake->regs[UMS9117_SDIO_SLOT_REG_RESET_STATE] |= value;
	if (reg == UMS9117_SDIO_SLOT_REG_RESET_CLEAR)
		fake->regs[UMS9117_SDIO_SLOT_REG_RESET_STATE] &= ~value;
	if (reg >= UMS9117_SDIO_SLOT_REG_CMD_MUX &&
	    reg <= UMS9117_SDIO_SLOT_REG_D1_PAD &&
	    fake->pin_write_count < UMS9117_SDIO_SLOT_PIN_COUNT) {
		fake->pin_writes[fake->pin_write_count] = reg;
		fake->pin_values[fake->pin_write_count++] = value;
	}
	fake->writes++;
}

static u32 fake_controller_read(void *context, enum ums9117_sdio_reg reg)
{
	return ((struct fake_slot *)context)->controller[reg];
}

static void fake_controller_write(void *context, enum ums9117_sdio_reg reg,
				  u32 value)
{
	struct fake_slot *fake = context;

	if (reg == UMS9117_SDIO_REG_INTERRUPT_STATUS)
		fake->controller[reg] &= ~value;
	else if (reg == UMS9117_SDIO_REG_CLOCK_RESET)
		fake->controller[reg] = value & ~UMS9117_SDIO_HOST_RESET;
	else
		fake->controller[reg] = value;
	fake->writes++;
}

static u64 fake_time_us(void *context)
{
	return ((struct fake_slot *)context)->time_us;
}

static void fake_delay_us(void *context, u32 usec)
{
	((struct fake_slot *)context)->time_us += usec;
}

static void fake_sleep_us(void *context, u32 min, u32 max)
{
	(void)max;
	fake_delay_us(context, min);
}

static int fake_adi_transaction(void *context)
{
	(void)context;
	return 0;
}

static int fake_adi_read(void *context, enum ums9117_sdio_slot_analog_reg reg,
			 u16 *value)
{
	*value = ((struct fake_slot *)context)->analog[reg];
	return 0;
}

static int fake_adi_write(void *context, enum ums9117_sdio_slot_analog_reg reg,
			  u16 value)
{
	struct fake_slot *fake = context;

	fake->analog[reg] = value;
	fake->writes++;
	return 0;
}

static void fake_sleep_ms(void *context, u32 msec)
{
	((struct fake_slot *)context)->sleep_ms += msec;
}

static struct ums9117_sdio_slot_io fake_io(struct fake_slot *fake)
{
	struct ums9117_sdio_slot_io io = {
		.context = fake,
		.controller = {
			.context = fake,
			.read = fake_controller_read,
			.write = fake_controller_write,
			.time_us = fake_time_us,
			.delay_us = fake_delay_us,
			.sleep_us = fake_sleep_us,
		},
		.read = fake_read,
		.write = fake_write,
		.adi_begin = fake_adi_transaction,
		.adi_read = fake_adi_read,
		.adi_write = fake_adi_write,
		.adi_end = fake_adi_transaction,
		.sleep_ms = fake_sleep_ms,
	};

	return io;
}

static int test_cold_takeover(void)
{
	struct fake_slot fake = { 0 };
	struct ums9117_sdio_slot_io io = fake_io(&fake);
	struct ums9117_sdio_slot_state state = { 0 };
	int failed = 0;

	fake.regs[UMS9117_SDIO_SLOT_REG_GATE_STATE] = 0x180U;
	fake.analog[UMS9117_SDIO_SLOT_ANALOG_CORE_VOLT] = 0x0050U;
	fake.analog[UMS9117_SDIO_SLOT_ANALOG_IO_VOLT] = 0x006fU;
	fake.controller[UMS9117_SDIO_REG_PRESENT_STATE] =
		UMS9117_SDIO_DAT0_LEVEL;
	fake.controller[UMS9117_SDIO_REG_CLOCK_RESET] =
		UMS9117_SDIO_CLOCK_CARD_EN | UMS9117_SDIO_CLOCK_INT_EN;
	fake.controller[UMS9117_SDIO_REG_INTERRUPT_SIGNAL_ENABLE] = 0xffU;
	failed |= expect(
		ums9117_sdio_slot_snapshot(&io, &state) == -EBUSY,
		"ordinary snapshot accepted an inherited active controller");
	failed |= expect(!ums9117_sdio_slot_takeover(&io, 100U),
			 "cold controller takeover failed");
	failed |= expect(
		fake.regs[UMS9117_SDIO_SLOT_REG_GATE_STATE] == 0x100U &&
			!(fake.controller[UMS9117_SDIO_REG_CLOCK_RESET] &
			  UMS9117_SDIO_CLOCK_CARD_EN) &&
			!fake.controller
				 [UMS9117_SDIO_REG_INTERRUPT_SIGNAL_ENABLE],
		"cold takeover did not quiesce the controller and gate");
	failed |= expect(!ums9117_sdio_slot_snapshot(&io, &state),
			 "slot snapshot failed after cold takeover");

	fake.regs[UMS9117_SDIO_SLOT_REG_GATE_STATE] = 0x80U;
	fake.controller[UMS9117_SDIO_REG_PRESENT_STATE] = 0;
	failed |= expect(ums9117_sdio_slot_takeover(&io, 20U) == -ETIMEDOUT &&
				 fake.regs[UMS9117_SDIO_SLOT_REG_GATE_STATE] ==
					 0x80U,
			 "busy cold controller was gated without quiescence");
	return failed;
}

static int expect(bool condition, const char *message)
{
	if (condition)
		return 0;
	fprintf(stderr, "%s\n", message);
	return 1;
}

static int test_voltage_admission(void)
{
	struct fake_slot fake = { 0 };
	struct ums9117_sdio_slot_io io = fake_io(&fake);
	struct ums9117_sdio_slot_state state = { 0 };
	int failed = 0;

	fake.analog[UMS9117_SDIO_SLOT_ANALOG_CORE_VOLT] = 0x0050U;
	fake.analog[UMS9117_SDIO_SLOT_ANALOG_IO_VOLT] = 0x006eU;
	failed |= expect(ums9117_sdio_slot_snapshot(&io, &state) == -ERANGE,
			 "unexpected voltage baseline was admitted");
	failed |= expect(!state.snapshots_valid && !fake.writes,
			 "voltage rejection changed the slot");
	fake.analog[UMS9117_SDIO_SLOT_ANALOG_IO_VOLT] = 0x006fU;
	failed |= expect(!ums9117_sdio_slot_snapshot(&io, &state),
			 "expected voltage baseline was rejected");
	failed |= expect(state.snapshots_valid && !fake.writes,
			 "slot snapshot changed hardware state");
	return failed;
}

static int test_slot_activation_pins(void)
{
	static const struct {
		enum ums9117_sdio_slot_reg reg;
		u32 address;
		u32 value;
	} pins[] = {
		{ UMS9117_SDIO_SLOT_REG_CMD_MUX, 0x402a0128, 0 },
		{ UMS9117_SDIO_SLOT_REG_CMD_PAD, 0x402a0528, 0x00182084 },
		{ UMS9117_SDIO_SLOT_REG_D0_MUX, 0x402a012c, 0 },
		{ UMS9117_SDIO_SLOT_REG_D0_PAD, 0x402a052c, 0x00182084 },
		{ UMS9117_SDIO_SLOT_REG_CLK_MUX, 0x402a0134, 0 },
		{ UMS9117_SDIO_SLOT_REG_CLK_PAD, 0x402a0534, 0x00302001 },
		{ UMS9117_SDIO_SLOT_REG_D3_MUX, 0x402a0120, 0 },
		{ UMS9117_SDIO_SLOT_REG_D3_PAD, 0x402a0520, 0x00182084 },
		{ UMS9117_SDIO_SLOT_REG_D2_MUX, 0x402a0124, 0 },
		{ UMS9117_SDIO_SLOT_REG_D2_PAD, 0x402a0524, 0x00182084 },
		{ UMS9117_SDIO_SLOT_REG_D1_MUX, 0x402a0130, 0 },
		{ UMS9117_SDIO_SLOT_REG_D1_PAD, 0x402a0530, 0x00182084 },
	};
	static const struct {
		enum ums9117_sdio_slot_analog_reg reg;
		u32 address;
		u32 offset;
	} analog[] = {
		{ UMS9117_SDIO_SLOT_ANALOG_CORE_PD, 0x40608d00, 0xd00 },
		{ UMS9117_SDIO_SLOT_ANALOG_CORE_VOLT, 0x40608d04, 0xd04 },
		{ UMS9117_SDIO_SLOT_ANALOG_IO_PD, 0x40608d0c, 0xd0c },
		{ UMS9117_SDIO_SLOT_ANALOG_IO_VOLT, 0x40608d10, 0xd10 },
	};
	struct fake_slot fake = { 0 };
	struct ums9117_sdio_slot_io io = fake_io(&fake);
	struct ums9117_sdio_slot_state state = { 0 };
	unsigned int i;
	int failed = 0;

	for (i = 0; i < sizeof(analog) / sizeof(analog[0]); ++i)
		failed |= expect(
			ums9117_sdio_slot_analog_address(analog[i].reg) ==
					analog[i].address &&
				ums9117_sdio_slot_analog_offset(
					analog[i].reg) == analog[i].offset,
			"SD regulator addresses changed");
	fake.analog[UMS9117_SDIO_SLOT_ANALOG_CORE_VOLT] = 0x50;
	fake.analog[UMS9117_SDIO_SLOT_ANALOG_IO_VOLT] = 0x6f;
	fake.controller[UMS9117_SDIO_REG_HOST_VERSION] = 0x00040000;
	failed |= expect(!ums9117_sdio_slot_snapshot(&io, &state),
			 "slot snapshot failed");
	failed |= expect(!ums9117_sdio_slot_activate(&io, &state),
			 "slot activation failed");
	failed |= expect(fake.pin_write_count == 12,
			 "slot activation did not write all pins");
	for (i = 0; i < sizeof(pins) / sizeof(pins[0]); ++i) {
		const struct ums9117_sdio_resource *resource =
			ums9117_sdio_slot_resource(pins[i].reg);

		failed |= expect(resource &&
					 resource->address == pins[i].address &&
					 resource->size == 4,
				 "slot pin resource changed");
		failed |= expect(fake.pin_writes[i] == pins[i].reg &&
					 fake.pin_values[i] == pins[i].value,
				 "slot pin write order or value changed");
	}
	failed |= expect(fake.sleep_ms == 600,
			 "slot power cycle did not settle both transitions");
	return failed;
}

static int test_card_detect_ownership(void)
{
	struct fake_slot fake = { 0 };
	struct ums9117_sdio_slot_io io = fake_io(&fake);
	struct ums9117_sdio_slot_state state = { 0 };
	int failed = 0;

	fake.regs[UMS9117_SDIO_SLOT_REG_CARD_DETECT_MASK] = 2U;
	failed |= expect(ums9117_sdio_slot_enable_card_detect(&io, &state) ==
				 -EBUSY,
			 "card detection took an already owned EIC bank");
	failed |= expect(!fake.writes && !state.card_detect_owned,
			 "failed EIC admission changed ownership");
	fake.regs[UMS9117_SDIO_SLOT_REG_CARD_DETECT_MASK] = 0;
	failed |= expect(!ums9117_sdio_slot_enable_card_detect(&io, &state),
			 "idle EIC could not be acquired");
	failed |= expect(fake.regs[UMS9117_SDIO_SLOT_REG_CARD_DETECT_MASK] ==
					 1U &&
				 fake.sleep_ms > 0,
			 "EIC input was not enabled and settled");
	failed |= expect(ums9117_sdio_slot_card_present(&io, &state) == 1,
			 "active-low card detect missed an inserted card");
	fake.regs[UMS9117_SDIO_SLOT_REG_CARD_DETECT_DATA] = 1U;
	failed |= expect(ums9117_sdio_slot_card_present(&io, &state) == 0,
			 "active-low card detect missed card removal");
	fake.regs[UMS9117_SDIO_SLOT_REG_CARD_DETECT_MASK] |= 4U;
	failed |= expect(!ums9117_sdio_slot_restore_card_detect(&io, &state),
			 "card-detect ownership was not released");
	failed |= expect(fake.regs[UMS9117_SDIO_SLOT_REG_CARD_DETECT_MASK] ==
					 4U &&
				 !state.card_detect_owned,
			 "EIC release changed a separately owned input");
	failed |= expect(ums9117_sdio_slot_card_present(&io, &state) == -EIO,
			 "released card-detect input was still trusted");
	fake.regs[UMS9117_SDIO_SLOT_REG_CARD_DETECT_MASK] = 0;
	failed |=
		expect(!ums9117_sdio_slot_enable_card_detect(&io, &state) &&
			       ums9117_sdio_slot_card_present(&io, &state) == 0,
		       "empty slot was not admitted with card absent");
	return failed;
}

static int test_power_preserves_voltage_and_other_pmic_bits(void)
{
	struct fake_slot fake = { 0 };
	struct ums9117_sdio_slot_io io = fake_io(&fake);
	struct ums9117_sdio_slot_state state = { 0 };
	u32 settled_ms;
	int failed = 0;

	fake.analog[UMS9117_SDIO_SLOT_ANALOG_CORE_PD] = 0x2221U;
	fake.analog[UMS9117_SDIO_SLOT_ANALOG_IO_PD] = 0x4441U;
	fake.analog[UMS9117_SDIO_SLOT_ANALOG_CORE_VOLT] = 0x0050U;
	fake.analog[UMS9117_SDIO_SLOT_ANALOG_IO_VOLT] = 0x006fU;
	failed |= expect(ums9117_sdio_slot_set_slot_power(&io, &state, true) ==
					 -EINVAL &&
				 !fake.writes,
			 "inactive slot changed its rails");
	state.platform_active = true;
	failed |= expect(!ums9117_sdio_slot_set_slot_power(&io, &state, true),
			 "slot power-on failed");
	failed |= expect(
		fake.analog[UMS9117_SDIO_SLOT_ANALOG_CORE_PD] == 0x2220U &&
			fake.analog[UMS9117_SDIO_SLOT_ANALOG_IO_PD] ==
				0x4440U &&
			state.rails_on && fake.sleep_ms == 300,
		"power-on changed other PMIC bits or skipped settling");
	settled_ms = fake.sleep_ms;
	failed |= expect(!ums9117_sdio_slot_set_slot_power(&io, &state, true) &&
				 fake.sleep_ms == settled_ms,
			 "unchanged rails caused another settling delay");
	failed |= expect(!ums9117_sdio_slot_set_slot_power(&io, &state, false),
			 "slot power-off failed");
	failed |= expect(
		fake.analog[UMS9117_SDIO_SLOT_ANALOG_CORE_PD] == 0x2221U &&
			fake.analog[UMS9117_SDIO_SLOT_ANALOG_IO_PD] ==
				0x4441U &&
			!state.rails_on && fake.sleep_ms == settled_ms + 300,
		"power-off changed other PMIC bits or skipped settling");
	failed |= expect(
		fake.analog[UMS9117_SDIO_SLOT_ANALOG_CORE_VOLT] == 0x0050U &&
			fake.analog[UMS9117_SDIO_SLOT_ANALOG_IO_VOLT] ==
				0x006fU,
		"slot power operation rewrote VSEL");
	return failed;
}

int main(void)
{
	return test_voltage_admission() | test_card_detect_ownership() |
	       test_power_preserves_voltage_and_other_pmic_bits() |
	       test_cold_takeover() | test_slot_activation_pins();
}
