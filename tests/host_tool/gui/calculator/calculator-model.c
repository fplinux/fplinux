/* SPDX-License-Identifier: GPL-2.0-only */
#include "calculator.h"

#include <assert.h>
#include <errno.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static void type(struct fplinux_calculator *calculator, const char *keys)
{
	for (; *keys; keys++)
		fplinux_calculator_input(calculator, *keys);
}

static void expect_display(const struct fplinux_calculator *calculator,
			   char separator, const char *expected)
{
	char text[64];

	fplinux_calculator_display(calculator, separator, text, sizeof(text));
	assert(!strcmp(text, expected));
}

static void arithmetic(void)
{
	static const struct {
		const char *keys;
		const char *expected;
	} cases[] = {
		{ "2+3=", "5" },	 { "2+3*4=", "20" },
		{ "20/4-3=", "2" },	 { "1.5#+2.25=", "0.75" },
		{ "0.1+0.2-0.3=", "0" }, { "5+#2=", "3" },
		{ "7+-2=", "5" },
	};

	for (size_t index = 0; index < sizeof(cases) / sizeof(cases[0]);
	     index++) {
		struct fplinux_calculator calculator = { 0 };

		type(&calculator, cases[index].keys);
		expect_display(&calculator, '.', cases[index].expected);
		assert(fplinux_calculator_get_state(&calculator) ==
		       FPLINUX_CALCULATOR_RESULT);
		assert(!fplinux_calculator_can_evaluate(&calculator));
	}
}

static void decimal_and_sign(void)
{
	struct fplinux_calculator calculator = { 0 };

	type(&calculator, ".25#");
	expect_display(&calculator, ',', "-0,25");
	assert(!fplinux_calculator_input(&calculator, '.'));
	type(&calculator, "*4=");
	expect_display(&calculator, '.', "-1");
	type(&calculator, "#");
	expect_display(&calculator, '.', "1");
	type(&calculator, "9");
	expect_display(&calculator, '.', "9");
	assert(fplinux_calculator_get_state(&calculator) ==
	       FPLINUX_CALCULATOR_FIRST_NUMBER);
}

static void divide_by_zero_and_recovery(void)
{
	struct fplinux_calculator calculator = { 0 };

	type(&calculator, "8/0=");
	assert(fplinux_calculator_get_state(&calculator) ==
	       FPLINUX_CALCULATOR_ERROR);
	assert(calculator.error == FPLINUX_CALCULATOR_DIVIDE_BY_ZERO);
	expect_display(&calculator, '.', "");
	assert(!fplinux_calculator_can_evaluate(&calculator));
	type(&calculator, "4+2=");
	expect_display(&calculator, '.', "6");
	type(&calculator, "/0=+");
	assert(fplinux_calculator_get_state(&calculator) ==
	       FPLINUX_CALCULATOR_EMPTY);
	expect_display(&calculator, '.', "0");
	type(&calculator, "1/0=.5*8=");
	expect_display(&calculator, '.', "4");
}

static void overflow_and_recovery(void)
{
	struct fplinux_calculator calculator = { 0 };
	struct fplinux_calculator restored;
	uint8_t saved[FPLINUX_CALCULATOR_SAVE_BYTES];
	size_t length;

	type(&calculator, "999999999999*");
	for (unsigned int index = 0; index < 24; index++)
		type(&calculator, "999999999999*");
	type(&calculator, "999999999999=");
	assert(fplinux_calculator_get_state(&calculator) ==
	       FPLINUX_CALCULATOR_ERROR);
	length = fplinux_calculator_save(&calculator, saved, sizeof(saved));
	assert(fplinux_calculator_restore(&restored, saved, length));
	assert(restored.error == FPLINUX_CALCULATOR_OVERFLOW);
	type(&restored, "2+3=");
	expect_display(&restored, '.', "5");
}

static void limits_delete_and_reset(void)
{
	struct fplinux_calculator calculator = { 0 };

	type(&calculator, "12345678901.2#");
	expect_display(&calculator, '.', "-12345678901.2");
	assert(fplinux_calculator_input(&calculator, '3') == 2);
	expect_display(&calculator, '.', "-12345678901.2");
	type(&calculator, "<3");
	expect_display(&calculator, '.', "-12345678901.3");
	type(&calculator, "C12+<3");
	expect_display(&calculator, '.', "123");
	assert(!fplinux_calculator_can_evaluate(&calculator));
	type(&calculator, "+4");
	assert(fplinux_calculator_can_evaluate(&calculator));
	type(&calculator, "=C");
	expect_display(&calculator, '.', "0");
	assert(!fplinux_calculator_input(&calculator, '<'));
	assert(!fplinux_calculator_input(&calculator, 'C'));
	assert(!fplinux_calculator_input(&calculator, 'q'));
	type(&calculator, "00");
	expect_display(&calculator, '.', "0");
	assert(!fplinux_calculator_input(&calculator, '0'));
}

static void saved_calculation_continues(void)
{
	/* [pending operation, "+", binary64 12.5, "3."] */
	static const uint8_t pending[] = {
		0x84, 0x01, 0x61, '+',	0xfb, 0x40, 0x29, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x62, '3',  '.',
	};
	struct fplinux_calculator original = { 0 };
	struct fplinux_calculator restored;
	uint8_t saved[FPLINUX_CALCULATOR_SAVE_BYTES];
	size_t length;

	type(&original, "12.5+3.");
	length = fplinux_calculator_save(&original, saved, sizeof(saved));
	assert(length == sizeof(pending) && !memcmp(saved, pending, length));
	assert(fplinux_calculator_restore(&restored, pending, sizeof(pending)));
	type(&restored, "25=");
	expect_display(&restored, '.', "15.75");
	length = fplinux_calculator_save(&restored, saved, sizeof(saved));
	assert(fplinux_calculator_restore(&original, saved, length));
	type(&original, "*4=");
	expect_display(&original, '.', "63");
	type(&original, "/0=");
	length = fplinux_calculator_save(&original, saved, sizeof(saved));
	assert(fplinux_calculator_restore(&restored, saved, length));
	assert(restored.error == FPLINUX_CALCULATOR_DIVIDE_BY_ZERO);
	type(&restored, "7-2=");
	expect_display(&restored, '.', "5");

	type(&restored, "C12+#12345678901.2");
	length = fplinux_calculator_save(&restored, saved, sizeof(saved));
	assert(fplinux_calculator_restore(&original, saved, length));
	expect_display(&original, ',', "-12345678901,2");
	type(&original, "=");
	expect_display(&original, '.', "-12345678889.2");
}

static void persisted_accumulator_keeps_binary64_precision(void)
{
	static const double values[] = {
		0x1.0000000000001p0,
		DBL_TRUE_MIN,
		-DBL_MAX,
		-0.0,
	};

	for (size_t index = 0; index < sizeof(values) / sizeof(values[0]);
	     ++index) {
		struct fplinux_calculator original = {
			.accumulator = values[index],
			.result = true,
		};
		struct fplinux_calculator restored;
		uint8_t saved[FPLINUX_CALCULATOR_SAVE_BYTES];
		size_t length;

		length = fplinux_calculator_save(&original, saved,
						 sizeof(saved));
		assert(fplinux_calculator_restore(&restored, saved, length));
		assert(restored.result &&
		       restored.accumulator == values[index]);
		assert(signbit(restored.accumulator) == signbit(values[index]));
	}
}

static void saved_editable_states(void)
{
	static const char *const inputs[] = { "", "12.", "12+", "0.25#" };

	for (size_t i = 0; i < sizeof(inputs) / sizeof(inputs[0]); ++i) {
		struct fplinux_calculator original = { 0 }, restored;
		uint8_t saved[FPLINUX_CALCULATOR_SAVE_BYTES];
		size_t length;

		type(&original, inputs[i]);
		length = fplinux_calculator_save(&original, saved,
						 sizeof(saved));
		assert(length &&
		       fplinux_calculator_restore(&restored, saved, length));
		assert(fplinux_calculator_get_state(&restored) ==
		       fplinux_calculator_get_state(&original));
		assert(!strcmp(restored.entry, original.entry));
		assert(restored.operation == original.operation);
		assert(restored.accumulator == original.accumulator);
	}
}

static void malformed_record_clears_the_calculator(void)
{
	static const struct {
		uint8_t bytes[12];
		size_t length;
	} invalid[] = {
		{ { 0x81, 0x05 }, 2 }, /* Unknown mode. */
		{ { 0x82, 0x03, 0x00 }, 3 }, /* Extra field. */
		{ { 0x81, 0x03, 0x00 }, 3 }, /* Trailing CBOR data. */
		{ { 0x82, 0x00, 0x62, '1', '-' }, 5 }, /* Invalid entry. */
		{ { 0x82, 0x00, 0x62, '1', 0 }, 5 }, /* Embedded NUL. */
		{ { 0x82, 0x02, 0x01 }, 3 }, /* Integer accumulator. */
		{ { 0x82, 0x02, 0xfb, 0x7f, 0xf0 }, 11 }, /* Infinity. */
		{ { 0x82, 0x02, 0xfb, 0x40, 0x29 },
		  10 }, /* Truncated float64. */
	};

	for (size_t index = 0; index < sizeof(invalid) / sizeof(invalid[0]);
	     ++index) {
		struct fplinux_calculator calculator = { .entry = "5" };

		assert(!fplinux_calculator_restore(&calculator,
						   invalid[index].bytes,
						   invalid[index].length));
		assert(errno == EINVAL);
		expect_display(&calculator, '.', "0");
	}
}

static void small_operand_stays_editable(void)
{
	struct fplinux_calculator calculator = { 0 };

	type(&calculator, "0.00001+<2");
	expect_display(&calculator, '.', "0.000012");
	type(&calculator, "C0.00001#+<2");
	expect_display(&calculator, '.', "-0.000012");
	type(&calculator, "C0.00000000001+<");
	assert(fplinux_calculator_input(&calculator, '2') ==
	       FPLINUX_CALCULATOR_DIGIT_LIMIT);
	expect_display(&calculator, '.', "0.00000000001");
	type(&calculator, "C0.000001*0.000001=+<");
	assert(fplinux_calculator_get_state(&calculator) ==
	       FPLINUX_CALCULATOR_RESULT);
	expect_display(&calculator, '.', "1e-12");
}

static void number_formatting(void)
{
	static const struct {
		double value;
		const char *expected;
	} cases[] = {
		{ -0.0, "0" },
		{ 123456789012.0, "123456789012" },
		{ 1500000000000000.0, "1.5e15" },
		{ 0.00000015, "1.5e-7" },
		{ -1234567890120000000000000000000.0, "-1.23456789e30" },
	};

	for (size_t index = 0; index < sizeof(cases) / sizeof(cases[0]);
	     index++) {
		char text[64];

		fplinux_calculator_format(cases[index].value, '.', text,
					  sizeof(text));
		assert(!strcmp(text, cases[index].expected));
		assert(strlen(text) <= 14);
	}
}

int main(void)
{
	arithmetic();
	decimal_and_sign();
	divide_by_zero_and_recovery();
	overflow_and_recovery();
	limits_delete_and_reset();
	small_operand_stays_editable();
	saved_calculation_continues();
	persisted_accumulator_keeps_binary64_precision();
	saved_editable_states();
	malformed_record_clears_the_calculator();
	number_formatting();
	puts("calculator-model: arithmetic, editing and saved continuation passed");
	return 0;
}
