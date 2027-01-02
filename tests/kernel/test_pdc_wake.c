// SPDX-License-Identifier: APSL-2.0
// Host test for unified SM8750 PDC v3.2, TLMM wakeup enable, PMK8550 RTC/PON, and SPMI APID dispatch.

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "sm8750_pdc.h"
#include "sm8750_pm_policy.h"

static volatile uint32_t hall[4], fp[4];
static volatile uint32_t *piano_hall = hall, *sm8750_fp = fp;
static uint32_t sm8750_gpio_fp, pdc;
static bool sm8750_pdc_fp_armed, enabled, fail_enable;
#define KERN_SUCCESS 0
#define __builtin_arm_dsb(x) ((void)0)

static uint32_t
sm8750_pdc_rd32(uint32_t off)
{
	assert(off == SM8750_PDC_IRQ_CFG_BASE + 4 * 124);
	return pdc;
}

static void
sm8750_pdc_wr32(uint32_t off, uint32_t val)
{
	assert(off == SM8750_PDC_IRQ_CFG_BASE + 4 * 124);
	pdc = val;
}

static void
sm8750_pdc_set_spi_level(uint32_t id, bool level)
{
	assert(id == 667 && !level);
}

static int
armcpu_spi_set_enabled(uint32_t id, bool on)
{
	assert(id == 667);
	if (on && fail_enable) return -1;
	enabled = on;
	return KERN_SUCCESS;
}

#include "fp_wake.inc"

static void
test_fp_wake(void)
{
	assert(sm8750_tlmm_gpio_to_pdc_pin(85) == 124 && sm8750_pdc_pin_to_intid(124) == 667);
	assert(SM8750_SRC_FINGERPRINT == 0x20 && SM8750_WAKE_FINGERPRINT == 10);
	hall[1] = 1;
	fp[2] = SM8750_TLMM_WAKEUP_PRESENT | SM8750_TLMM_RAW_STATUS;
	sm8750_pm_wake_arm_fp(0x20);
	assert(!enabled && !pdc);
	sm8750_gpio_fp = 85;
	sm8750_pm_wake_arm_fp(0x13);
	assert(!enabled && !pdc);
	hall[1] = 0;
	sm8750_pm_wake_arm_fp(0x33);
	assert(!enabled && !pdc);
	hall[1] = 1;
	fp[2] &= ~SM8750_TLMM_RAW_STATUS;
	sm8750_pm_wake_arm_fp(0x33);
	assert(!enabled && !pdc);
	fp[2] |= SM8750_TLMM_RAW_STATUS;
	fail_enable = true;
	sm8750_pm_wake_arm_fp(0x33);
	assert(!enabled && !sm8750_pdc_fp_armed && !(pdc & SM8750_PDC_IRQ_ENABLE));
	assert(!(fp[2] & SM8750_TLMM_WAKEUP_ENABLE));
	fail_enable = false;
	sm8750_pm_wake_arm_fp(0x33);
	assert(enabled && (pdc & SM8750_PDC_IRQ_ENABLE) && (fp[2] & SM8750_TLMM_WAKEUP_ENABLE));
	assert((pdc & SM8750_PDC_TYPE_MASK) == SM8750_PDC_EDGE_RISING);
	fp[3] = 1;
	assert(sm8750_handle_fp_irq() == 10 && !enabled && !(pdc & SM8750_PDC_IRQ_ENABLE));
	assert(sm8750_handle_fp_irq() == 0 && fp[3] == 1);
	sm8750_pm_wake_arm_fp(0x33);
	hall[1] = 0;
	assert(sm8750_handle_fp_irq() == 0 && !enabled && fp[3] == 1);
}

static void
test_pdc_ranges_and_spicfg(void)
{
	assert(sm8750_tlmm_gpio_to_pdc_pin(80u) == 122u);
	assert(sm8750_tlmm_gpio_to_pdc_pin(97u) == 0u);
	assert(sm8750_tlmm_gpio_to_pdc_pin(95u) == 128u);
	assert(sm8750_tlmm_gpio_to_pdc_pin(96u) == 0u);
	assert(sm8750_pdc_pin_to_intid(1u) == 778u);
	assert(sm8750_pdc_pin_to_intid(122u) == 665u);
	assert(sm8750_pdc_pin_to_intid(100u) == 643u);
	assert(sm8750_pdc_pin_to_intid(128u) == 671u);
	assert(sm8750_pdc_pin_to_intid(999u) == 0u);

	uint32_t off = 0u, mask = 0u;
	assert(sm8750_pdc_spi_cfg_pos(778u, &off, &mask));
	assert(off == 0xF0u + 23u * 4u && mask == (1u << (746u % 32u)));
	assert(sm8750_pdc_spi_cfg_pos(665u, &off, &mask));
	assert(off == 0xF0u + 19u * 4u && mask == (1u << (633u % 32u)));
	assert(sm8750_pdc_spi_cfg_pos(643u, &off, &mask));
	assert(off == 0xF0u + 19u * 4u && mask == (1u << (611u % 32u)));
	assert(!sm8750_pdc_spi_cfg_pos(16u, &off, &mask));

	uint32_t arm_g = sm8750_pdc_irq_cfg_arm(SM8750_PDC_GPIO_MASK | SM8750_PDC_GPIO_STS, SM8750_PDC_EDGE_RISING, true);
	assert((arm_g & SM8750_PDC_TYPE_MASK) == SM8750_PDC_EDGE_RISING);
	assert((arm_g & SM8750_PDC_IRQ_ENABLE) != 0u);
	assert((arm_g & (SM8750_PDC_GPIO_MASK | SM8750_PDC_GPIO_STS)) == 0u);
	uint32_t dis_g = sm8750_pdc_irq_cfg_disarm(arm_g, true);
	assert((dis_g & SM8750_PDC_IRQ_ENABLE) == 0u && (dis_g & SM8750_PDC_GPIO_MASK) != 0u);
}

static void
test_tlmm_wakeup_present_gating(void)
{
	/* Bit 7 is set ONLY when intr_wakeup_present_bit (bit 6) is present. */
	uint32_t with_present = sm8750_tlmm_intr_cfg_arm(SM8750_TLMM_WAKEUP_PRESENT, true);
	assert((with_present & SM8750_TLMM_WAKEUP_ENABLE) != 0u);
	assert((with_present & SM8750_TLMM_INTR_DET_MASK) == SM8750_TLMM_INTR_DET_RISING);
	assert((with_present & SM8750_TLMM_INTR_POL_HIGH) != 0u);

	uint32_t without_present = sm8750_tlmm_intr_cfg_arm(0u, true);
	assert((without_present & SM8750_TLMM_WAKEUP_ENABLE) == 0u);
	assert((sm8750_tlmm_intr_cfg_disarm(with_present) & SM8750_TLMM_WAKEUP_ENABLE) == 0u);
}

static void
test_rtc_wraparound_and_spmi_dispatch(void)
{
	const uint8_t b1[4] = { 0xffu, 0x00u, 0x00u, 0x00u };
	assert(!sm8750_rtc_needs_retry(b1, 0xffu));
	assert(sm8750_rtc_needs_retry(b1, 0x00u));
	assert(sm8750_rtc_le32(b1) == 0xffu);

	uint32_t acc[4] = { 0u, 0u, 0u, 0u };
	bool rtc_hit = false, pon_hit = false, foreign = false;

	/* Foreign APID (99) must set foreign=true and never match RTC (10) or PON (20). */
	acc[99u / 32u] = 1u << (99u % 32u);
	sm8750_spmi_dispatch_owned(acc, 4u, 10, SM8750_RTC_ALARM_IRQ_BIT, 20, SM8750_PON_PWRKEY_IRQ_BIT,
	    &rtc_hit, &pon_hit, &foreign);
	assert(!rtc_hit && !pon_hit && foreign);

	/* Owned RTC + PON match strictly on their own APIDs and bits. */
	acc[0] = (1u << 10) | (1u << 20);
	acc[99u / 32u] = 0u;
	sm8750_spmi_dispatch_owned(acc, 4u, 10, SM8750_RTC_ALARM_IRQ_BIT, 20, 0u, &rtc_hit, &pon_hit, &foreign);
	assert(rtc_hit && !pon_hit && !foreign);

	sm8750_spmi_dispatch_owned(acc, 4u, 10, 0u, 20, SM8750_PON_PWRKEY_IRQ_BIT, &rtc_hit, &pon_hit, &foreign);
	assert(!rtc_hit && pon_hit && !foreign);
}

static void
test_tlmm_clear_polarity_and_shared_restore(void)
{
	/* SM8750 TLMM INTR_STATUS (+0x0c) clears on writing 0 (pinctrl-msm.c intr_ack_high=0). */
	uint32_t sts = 1u;
	sts = sm8750_tlmm_intr_status_clear_val();
	assert(sts == 0u);

	/* Shared line restore policy: restore only when shared, armed, and not disabled for a foreign level IRQ. */
	assert(sm8750_pdc_shared_should_restore(true, true, false));
	assert(!sm8750_pdc_shared_should_restore(true, true, true));
	assert(!sm8750_pdc_shared_should_restore(true, false, false));
	assert(!sm8750_pdc_shared_should_restore(false, true, false));
}

struct mock_rtc_state {
	uint8_t ctrl;
	uint8_t ctrl2;
	uint32_t rw;
	uint8_t fail_reg;
	unsigned writes;
	uint8_t reg_log[8];
	uint8_t val_log[8];
};

static int
mock_rtc_read8(void *ctx, uint8_t reg, uint8_t *val)
{
	struct mock_rtc_state *s = (struct mock_rtc_state *)ctx;
	if (reg == SM8750_RTC_ALARM_CTRL_OFF) {
		*val = s->ctrl;
		return 0;
	}
	if (reg == SM8750_RTC_ALARM_CTRL2_OFF) {
		*val = s->ctrl2;
		return 0;
	}
	return -1;
}

static int
mock_rtc_write(void *ctx, uint8_t reg, const uint8_t *val, unsigned n)
{
	struct mock_rtc_state *s = (struct mock_rtc_state *)ctx;
	if (s->writes < 8u) {
		s->reg_log[s->writes] = reg;
		s->val_log[s->writes] = val[0];
	}
	s->writes++;
	if (reg == s->fail_reg) {
		return -1;
	}
	if (reg == SM8750_RTC_ALARM_CTRL_OFF && n == 1u) {
		s->ctrl = val[0];
		return 0;
	}
	if (reg == SM8750_RTC_ALARM_CTRL2_OFF && n == 1u) {
		s->ctrl2 = val[0];
		return 0;
	}
	if (reg == SM8750_RTC_ALARM_RW_OFF && n == 4u) {
		s->rw = sm8750_rtc_le32(val);
		return 0;
	}
	return -1;
}

static void
test_rtc_alarm_program(void)
{
	struct mock_rtc_state s = { .ctrl = SM8750_RTC_ALARM_EN_BIT, .ctrl2 = SM8750_RTC_ALARM_CLR_BIT };
	const struct sm8750_rtc_alarm_ops ops = { .read8 = mock_rtc_read8, .write = mock_rtc_write, .ctx = &s };

	assert(sm8750_rtc_alarm_program(&ops, 0x12345678u));
	assert(s.writes == 4u);
	assert(s.reg_log[0] == SM8750_RTC_ALARM_CTRL_OFF && (s.val_log[0] & SM8750_RTC_ALARM_EN_BIT) == 0u);
	assert(s.reg_log[1] == SM8750_RTC_ALARM_RW_OFF && s.rw == 0x12345678u);
	assert(s.reg_log[2] == SM8750_RTC_ALARM_CTRL2_OFF && (s.ctrl2 & SM8750_RTC_ALARM_CLR_BIT) == 0u);
	assert(s.reg_log[3] == SM8750_RTC_ALARM_CTRL_OFF && (s.ctrl & SM8750_RTC_ALARM_EN_BIT) != 0u);

	/* CTRL2 write failure must abort and leave ALARM_EN cleared. */
	struct mock_rtc_state bad = {
		.ctrl = SM8750_RTC_ALARM_EN_BIT,
		.ctrl2 = SM8750_RTC_ALARM_CLR_BIT,
		.fail_reg = SM8750_RTC_ALARM_CTRL2_OFF,
	};
	const struct sm8750_rtc_alarm_ops bad_ops = { .read8 = mock_rtc_read8, .write = mock_rtc_write, .ctx = &bad };
	assert(!sm8750_rtc_alarm_program(&bad_ops, 0x99u));
	assert((bad.ctrl & SM8750_RTC_ALARM_EN_BIT) == 0u);
	assert(bad.writes == 3u);
}

int
main(void)
{
	test_pdc_ranges_and_spicfg();
	test_fp_wake();
	test_tlmm_wakeup_present_gating();
	test_rtc_wraparound_and_spmi_dispatch();
	test_tlmm_clear_polarity_and_shared_restore();
	test_rtc_alarm_program();
	puts("test_pdc_wake: OK");
	return 0;
}
